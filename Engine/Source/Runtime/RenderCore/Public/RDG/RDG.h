#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGEventName.h"
#include "RDG/RDGResourceAllocator.h"
#include "RDG/RDGBlackboard.h"
#include "RDG/RDGDiagnostics.h"
#include "RDG/RDGParameters.h"
#include "RHICommandList.h"
#include "RHICompletion.h"
#include "Tasks/Task.h"

namespace Durin
{
	struct FRDGBufferTransfer;
	class FRHICommandList;
	class FRHIBufferUploadData;
	class FRHITextureUploadData;
	// Matched against stored texture writes in declaration order within the current name scope.
	struct FRDGTextureCaptureRequest final
	{
		std::string Name;
		std::optional<uint32> Version; // Zero-based. Omit to observe every matching write.
		bool bReadback = false;
		std::function<void(FRDGBuilder&, const FRDGTextureParameter&, uint32 CaptureId)> CreateContentCapturePass;
	};

	// Thread-confined, single-use graph lifecycle.
	enum class ERDGBuilderState : uint8
	{
		Building, Compiling, Preparing, Recording, Recorded
	};

	// Collect native range recorders in draw order. Only the parent resolves RDG bindings.
	class FRDGDispatchPassBuilder final
	{
	public:
		auto AddPrerequisite(Tasks::FTask Task) -> void
		{
			if (Task.IsValid()) Prerequisites.push_back(std::move(Task));
		}

		// A false result discards the parallel group. Already recorded inline commands cannot be retracted.
		template<class F>
		requires (std::same_as<std::invoke_result_t<F&, FRHICommandList&>, void>
			|| std::same_as<std::invoke_result_t<F&, FRHICommandList&>, bool>)
		auto Launch(F&& Record) -> void
		{
			Ranges.emplace_back([Fn = std::forward<F>(Record)](FRHICommandList& List) mutable {
				if constexpr (std::same_as<std::invoke_result_t<F&, FRHICommandList&>, bool>)
					return Fn(List);
				else
				{
					Fn(List);
					return true;
				}
			});
		}

	private:
		friend class FRDGBuilder;
		FRDGDispatchPassBuilder() = default;
		FRDGDispatchPassBuilder(const FRDGDispatchPassBuilder&) = delete;
		auto Record(FRHICommandList& Parent, const FRHIRenderPassInfo& Info, FName Name) -> void;
		std::vector<Tasks::FTask> Prerequisites;
		std::vector<TMoveOnlyFunction<bool(FRHICommandList&)>> Ranges;
	};

	namespace RDGPrivate
	{
		struct FPassRecorder
		{
			void* Callback = nullptr;
			void (*Invoke)(void*, FRHICommandList&, const void*, const FRDGBufferTransfer*) = nullptr;
			void (*Destroy)(void*) = nullptr;
			bool bOwnedList = false;
			void (*Dispatch)(void*, FRDGDispatchPassBuilder&, const void*) = nullptr;
		};

		template<class Function, class... Args>
		concept CPassRecorder = std::invocable<Function&, FRHICommandList&, Args...>
			|| std::invocable<Function&, FRHICommandListImmediate&, Args...>;
	}

	// Owns declarations, storage and private compilation records for one graph execution.
	// Thread-confined; all declaration methods require Building in every configuration.
	class FRDGBuilder final
	{
	public:
		RENDERCORE_API FRDGBuilder();
		RENDERCORE_API ~FRDGBuilder();

		FRDGBuilder(const FRDGBuilder&) = delete;
		auto operator=(const FRDGBuilder&)
			-> FRDGBuilder& = delete;
		FRDGBuilder(FRDGBuilder&&) = delete;
		auto operator=(FRDGBuilder&&)
			-> FRDGBuilder& = delete;

		// Graph setup completes before compilation reads inputs. Tasks may fill
		// private outputs but cannot author graph declarations.
		// Inline work waits for prerequisites and returns an empty (completed) handle.
		auto AddSetupTask(TMoveOnlyFunction<void()> Task, bool bCondition = true) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), nullptr, {}, Tasks::ETaskPriority::Normal, bCondition); }

		auto AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::ETaskPriority Priority, bool bCondition = true) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), nullptr, {}, Priority, bCondition); }

		auto AddSetupTask(TMoveOnlyFunction<void()> Task, std::span<const Tasks::FTask> Prerequisites,
			Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal, bool bCondition = true) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), nullptr, Prerequisites, Priority, bCondition); }

		auto AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::FPipe* Pipe,
			Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal, bool bCondition = true) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), Pipe, {}, Priority, bCondition); }

		RENDERCORE_API auto AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::FPipe* Pipe,
			std::span<const Tasks::FTask> Prerequisites, Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal,
			bool bCondition = true) -> Tasks::FTask;

		RENDERCORE_API auto ContainsUniformBuffer(FRDGUniformBufferRef Ref) const -> bool;

		// Graph objects may be destroyed on the delete task after the builder goes away.
		template<class T, class... Args>
		auto AllocObject(Args&&... Values) -> T*
		{
			const FStorageConstructionScope Scope(*this);
			auto* Object = std::construct_at(static_cast<T*>(AllocObjectStorage(sizeof(T), alignof(T))),
				std::forward<Args>(Values)...);
			if constexpr (!std::is_trivially_destructible_v<T>)
			{
				try
				{
					RegisterObjectDestructor(Object, [](void* Value) { std::destroy_at(static_cast<T*>(Value)); });
				}
				catch (...)
				{
					std::destroy_at(Object);
					throw;
				}
			}
			return Object;
		}

		// 1. Declare graph resources, uploads, and outputs. No GPU work runs here.
		// Qualify subsequent resource and pass declarations for a repeated graph section.
		RENDERCORE_API auto SetNameScope(std::string_view Scope) -> void;
		RENDERCORE_API auto RegisterExternalTexture(const FTextureRHIRef& Texture,
			std::string_view Name, ERHIAccess InitialAccess,
			ERHIAccess FinalAccess) -> FRDGTextureRef;
		// Reuse exact native views already prepared by the external texture owner.
		RENDERCORE_API auto RegisterExternalTexture(const FTextureRHIRef& Texture,
			std::string_view Name, ERHIAccess InitialAccess,
			ERHIAccess FinalAccess, std::shared_ptr<FRHITextureViewCache> ViewCache) -> FRDGTextureRef;
		RENDERCORE_API auto CreateTexture(const FRDGTextureDesc& Desc,
			std::string_view Name,
			ERHIAccess FinalAccess = ERHIAccess::None)
			-> FRDGTextureRef;
		// Register before creating the texture for readback flags. External textures retain their original usage.
		// The callback authors auxiliary passes synchronously. Their outputs are excluded from observation.
		RENDERCORE_API auto RequestTextureCapture(FRDGTextureCaptureRequest Request) -> void;
		// Owned description snapshot; foreign or non-texture handles have no description.
		RENDERCORE_API auto GetTextureDesc(FRDGTextureRef Texture) const -> std::optional<FRHITextureDesc>;
		RENDERCORE_API auto CreateSRV(FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range) -> FRDGTextureSRVRef;
		RENDERCORE_API auto CreateUAV(FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range) -> FRDGTextureUAVRef;
		RENDERCORE_API auto RegisterExternalBuffer(const FBufferRHIRef& Buffer,
			std::string_view Name, ERHIAccess InitialAccess,
			ERHIAccess FinalAccess) -> FRDGBufferRef;
		RENDERCORE_API auto FindExternalBuffer(FRHIBuffer* Buffer) const -> FRDGBufferRef;
		RENDERCORE_API auto CreateBuffer(const FRDGBufferDesc& Desc,
			std::string_view Name,
			ERHIAccess FinalAccess = ERHIAccess::None)
			-> FRDGBufferRef;
		RENDERCORE_API auto CreateSRV(FRDGBufferViewDesc Desc, EPixelFormat Format = EPixelFormat::Unknown) -> FRDGBufferSRVRef;
		RENDERCORE_API auto CreateUAV(FRDGBufferViewDesc Desc, EPixelFormat Format = EPixelFormat::Unknown) -> FRDGBufferUAVRef;
		RENDERCORE_API auto CreateBuffer(const FRDGBufferDesc& Desc, std::string_view Name,
			uint32 BytesPerElement, TMoveOnlyFunction<uint64()> NumElements,
			ERHIAccess FinalAccess = ERHIAccess::None) -> FRDGBufferRef;
		// Declares TransferWrite on the buffer and retains the upload payload.
		RENDERCORE_API auto QueueBufferUpload(FRDGBufferRef Buffer,
			uint32 Offset, FByteView Data, ERDGPassFlags Flags = ERDGPassFlags::Copy) -> FRDGPassHandle;
		RENDERCORE_API auto QueueBufferUploadOwned(FRDGBufferRef Buffer,
			uint32 Offset, FByteBuffer Data, ERDGPassFlags Flags = ERDGPassFlags::Copy) -> FRDGPassHandle;
		RENDERCORE_API auto QueueBufferUploadOwned(FRDGBufferRef Buffer,
			uint32 Offset, TMoveOnlyFunction<FByteBuffer()> Data, ERDGPassFlags Flags = ERDGPassFlags::Copy) -> FRDGPassHandle;
		// Resolve once in declaration order during compilation. The command retains the immutable
		// source independently of graph storage, including segmented uploads.
		RENDERCORE_API auto QueueBufferUploadPayload(FRDGBufferRef Buffer, uint32 Offset,
			TMoveOnlyFunction<std::shared_ptr<const FRHIBufferUploadData>()> Resolve, ERDGPassFlags Flags = ERDGPassFlags::Copy) -> FRDGPassHandle;
		// Snapshots source bytes and declares one mip/slice upload. Partial writes
		// preserve existing contents; complete overwrites may discard them.
		RENDERCORE_API auto QueueTextureUpload(FRDGTextureRef Texture,
			uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& Region,
			uint32 SourcePitch, FByteView Data, ERDGPassFlags Flags = ERDGPassFlags::Copy) -> FRDGPassHandle;
		RENDERCORE_API auto QueueTextureUpload(FRDGTextureRef Texture,
			uint32 MipIndex, const FUpdateTextureRegion3D& Region,
			uint32 SourceRowPitch, uint32 SourceDepthPitch, FByteView Data, ERDGPassFlags Flags = ERDGPassFlags::Copy) -> FRDGPassHandle;
		RENDERCORE_API auto CreateStructuredBuffer(std::string_view Name,
			uint32 Stride, FByteView Data,
			EBufferUsageFlags AdditionalUsage = EBufferUsageFlags::None)
			-> FRDGBufferRef;
		RENDERCORE_API auto CreateStructuredBufferOwned(std::string_view Name,
			uint32 Stride, FByteBuffer Data,
			EBufferUsageFlags AdditionalUsage = EBufferUsageFlags::None)
			-> FRDGBufferRef;
		RENDERCORE_API auto CreateStructuredBufferOwned(std::string_view Name,
			uint32 Stride, TMoveOnlyFunction<FByteBuffer()> Data,
			EBufferUsageFlags AdditionalUsage = EBufferUsageFlags::None) -> FRDGBufferRef;
		// Exports the complete resource through a terminal consumer. Every subresource
		// must have valid stored contents; Destination is published only after success.
		RENDERCORE_API auto QueueTextureExtraction(FRDGTextureRef Texture,
			FTextureRHIRef* Destination, ERHIAccess FinalAccess) -> void;
		// Requires a prior producer or valid imported contents.
		// Partial writes retain earlier producers; publication occurs only after success.
		RENDERCORE_API auto QueueBufferExtraction(FRDGBufferRef Buffer,
			FBufferRHIRef* Destination, ERHIAccess FinalAccess) -> void;

		// Fill before AddPass. All aliases must preserve resource declarations and shader bindings thereafter.
		template<CRDGParameters T>
		auto AllocParameters() -> T*
		{
			static_assert(std::is_standard_layout_v<T>);
			return AllocObject<T>();
		}

		template<CRDGParameters T>
		auto CreateUniformBuffer(const T& Values) -> TRDGUniformBufferRef<T>
		{
			static_assert(std::is_standard_layout_v<T>);
			TRDGUniformBufferRef<T> Ref;
			Ref.Uniform = AllocUniformBuffer(AllocObject<T>(Values), *GetRDGParameterLayout<T>());
			return Ref;
		}

		// Owned-list callbacks must support concurrent recording. Raster owns the native pass unless skipped.
		template<typename ParameterStruct, typename ExecuteFunction>
		requires CRDGParameters<ParameterStruct>
			&& (RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>
				|| RDGPrivate::CPassRecorder<ExecuteFunction>)
		auto AddPass(FRHIEventNameView Name, const ParameterStruct* Parameters, ERDGPassFlags Flags,
			ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle;

		template<CRDGParameters P, class F>
		requires std::invocable<F&, FRDGDispatchPassBuilder&, const P&>
		auto AddDispatchPass(FRHIEventNameView Name, const P* Parameters, ERDGPassFlags Flags, F&& Dispatch) -> FRDGPassHandle
		{
			using Callback = std::decay_t<F>;
			return AddParameterizedPass(Name, Parameters, Flags, *GetRDGParameterLayout<P>(), nullptr,
				sizeof(Callback), alignof(Callback), [&](void* Storage) {
					return RDGPrivate::FPassRecorder{
						.Callback = ::new (Storage) Callback(std::forward<F>(Dispatch)),
						.Destroy = [](void* Object) { std::destroy_at(static_cast<Callback*>(Object)); },
						.bOwnedList = true,
						.Dispatch = [](void* Object, FRDGDispatchPassBuilder& Builder, const void* Values) {
							std::invoke(*static_cast<Callback*>(Object), Builder, *static_cast<const P*>(Values));
						}};
				});
		}

		// Building only: Producer must precede Consumer in this builder. Retaining
		// Consumer retains Producer. Independent CPU recording callbacks may overlap.
		RENDERCORE_API auto AddPassDependency(FRDGPassHandle Producer,
			FRDGPassHandle Consumer) -> void;

		// 3. Compile, prepare, record, and publish outputs in one execution.
		RENDERCORE_API auto Execute(FRHICommandListImmediate& CommandList,
			FRDGResourceAllocator* Allocator = nullptr) noexcept -> void;
		// 4. Inspect lifecycle and diagnostics.
		RENDERCORE_API auto GetState() const -> ERDGBuilderState;
		// After Execute, report graph retention only. A retained pass can issue zero commands.
		RENDERCORE_API bool IsPassCulled(FRDGPassHandle Pass) const;
		// Successful terminal join of every using queue; absent before success.
		// Persistent external-resource owners use it to retire logical allocations.
		RENDERCORE_API auto GetGPUCompletion() const -> FRHIGPUSyncPointRef;
		// Scope GPU timing around the entire pass, including native raster boundaries.
		RENDERCORE_API void SetPassTimingQuery(FRDGPassHandle Pass, FGPUTimingQueryRHIRef Query);
		RENDERCORE_API void BeginTiming();
		RENDERCORE_API auto GetTiming() const -> FRDGTiming;
		// Owning pointer-free snapshots survive builder destruction.
		// Opt in before declaring passes. Capture only copies data collected by this graph.
		RENDERCORE_API void BeginCapture();
		auto IsCaptureEnabled() const -> bool { return Diagnostics != nullptr; }
		RENDERCORE_API auto Capture() const -> FRDGCapture;

	private:
		auto GetTextureUploadDesc(FRDGTextureRef Texture) -> const FRHITextureDesc&;
		friend RENDERCORE_API auto AddCopyBufferPass(FRDGBuilder&, FRHIEventNameView, FRDGBufferRef, uint32,
			FRDGBufferRef, uint32, uint32) -> FRDGPassHandle;
		auto ValidateBufferView(const FRDGBufferView* View, EBufferUsageFlags AllowedUsage) -> void;
		auto DeclareBuffer(const FRDGBufferDesc& Desc, std::string_view Name, ERHIAccess FinalAccess) -> FRDGBuffer*;
		auto ValidateTextureView(FRDGTextureRef Texture, const FRHITextureSubresourceRange& Range,
			ETextureCreateFlags RequiredUsage) -> void;
		auto QueueTextureUploadData(FRDGTextureRef Texture,
			std::shared_ptr<const FRHITextureUploadData> Data, ERDGPassFlags Flags) -> FRDGPassHandle;
		auto QueueBufferUploadData(FRDGBufferRef Buffer, FRDGBufferTransfer* Upload, ERDGPassFlags Flags,
			TMoveOnlyFunction<std::shared_ptr<const FRHIBufferUploadData>()> Resolve = {}) -> FRDGPassHandle;
		friend class FRDGPassResources;
		RENDERCORE_API auto RequireBuilding() const -> void;
		auto WaitForSetupTasks() -> void;
		auto Compile(const FRDGResourceAllocator* Allocator) -> std::expected<void, std::string>;
		void CollectDiagnostics(const std::vector<bool>& Retained);
		auto Record(FRHICommandListImmediate& CommandList,
			FRDGResourceAllocator* Allocator) -> void;
		struct FExecutionContext;
		RENDERCORE_API auto AllocUniformBuffer(const void* Data, const FRDGParameterLayout& Layout) -> FGraphUniformBuffer*;
		RENDERCORE_API auto AllocObjectStorage(size_t Size, size_t Alignment) -> void*;
		RENDERCORE_API auto RegisterObjectDestructor(void* Object, void (*Destroy)(void*)) -> void;
		auto AcquireResource(FExecutionContext& Context, uint32 ResourceId) -> void;
		auto AcquireBacking(FExecutionContext& Context, const FRDGAllocationRequest& Request) -> void;
		auto ReleaseResource(FExecutionContext& Context, uint32 ResourceId) -> void;
		auto PrepareExecution(FExecutionContext& Context,
			FRDGResourceAllocator* Allocator) -> void;
		auto RecordPasses(FRHICommandListImmediate& CommandList,
			FExecutionContext& Context) -> void;
		auto PublishExtractions(FExecutionContext& Context) -> void;
		struct FCompiledState;
		std::unique_ptr<FRDGCapture> Diagnostics;

		RENDERCORE_API auto BeginStorageConstruction() -> void;
		RENDERCORE_API auto EndStorageConstruction() -> void;
		// User constructors may call back into the builder before storage is ready.
		struct FStorageConstructionScope final
		{
			explicit FStorageConstructionScope(FRDGBuilder& InBuilder) : Builder(InBuilder)
			{ Builder.BeginStorageConstruction(); }
			~FStorageConstructionScope() { Builder.EndStorageConstruction(); }
			FRDGBuilder& Builder;
		};

		template<bool WithTransfer = false, typename ParameterStruct, typename ExecuteFunction>
		auto AddPassInternal(FRHIEventNameView Name, const ParameterStruct* Parameters, ERDGPassFlags Flags,
			ExecuteFunction&& Callback, const FRDGBufferTransfer* Transfer = nullptr) -> FRDGPassHandle;
		RENDERCORE_API auto AddParameterizedPass(FRHIEventNameView Name, const void* Parameters, ERDGPassFlags Flags,
			const FRDGParameterLayout& Layout, const FRDGBufferTransfer* Transfer, size_t Size, size_t Alignment,
			TMoveOnlyFunction<RDGPrivate::FPassRecorder(void*)> Construct) -> FRDGPassHandle;
		auto VisualizePassOutputs(uint32 PassIndex) -> void;
		struct FState;
		std::unique_ptr<FState> State;

	public:
		RENDERCORE_API auto GetBlackboard() -> FRDGBlackboard&;
		// Authoring transactions expire with the builder, even when execution storage survives it.
		auto GetBuilderLifetime() -> std::weak_ptr<void>
		{
			if (!BuilderLifetime) BuilderLifetime = std::make_shared<uint8>();
			return BuilderLifetime;
		}

	private:
		std::shared_ptr<void> BuilderLifetime;
	};
} // namespace Durin

#include "RDG/RDGBuilder.inl"
