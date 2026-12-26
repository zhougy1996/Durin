#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGResourceAllocator.h"
#include "RDG/RDGBlackboard.h"
#include "RDG/RDGDiagnostics.h"
#include "RDG/RDGExecution.h"
#include "RDG/RDGParameters.h"
#include "RDG/RDGPass.h"
#include "Tasks/Task.h"

namespace Durin
{
	namespace RDGPrivate
	{
		enum class EQueueMode : uint8 { GraphicsOnly, Independent, IndependentSharedReads };
	}

	class FRHICommandList;
	class FRHIParallelRenderPassInfo;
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

	enum class ERDGSetupTaskWaitPoint : uint8
	{
		Compile, // Produces data required by logical compilation.
		Resources, // Produces immutable inputs to descriptor and range resolution.
		Execute  // Independent of compilation, required before resource preparation.
	};

	struct FRDGBuilderOptions final
	{
		bool bEnablePassCulling = false;
		bool bEnableAsyncCompute = false;
		bool bEnableTransientAliasing = false;
		bool bMeasureTime = false;
		FRDGBudget Budget{};
	};

	namespace RDGPrivate
	{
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

		RENDERCORE_API static auto LaunchParallelRecording(const char* Name, const FRHICommandListBase& Parent,
			FRHISubCommandList& Child, TMoveOnlyFunction<void(FRHISubCommandList&)> Record,
			std::span<const Tasks::FTask> Prerequisites) -> Tasks::FTask;
		RENDERCORE_API static void WaitForParallelRecording(const Tasks::FTask& Task);
		RENDERCORE_API static auto GetAsyncExecuteTask() -> Tasks::FTask;
		RENDERCORE_API static auto GetAsyncDeleteTask() -> Tasks::FTask;
		RENDERCORE_API static void WaitForAsyncExecuteTask();
		RENDERCORE_API static void WaitForAsyncDeleteTask();

		// An immediate callback can publish observations once its own child recordings finish.
		RENDERCORE_API static void AddDispatchCompletion(FRHICommandListImmediate& Parent, TMoveOnlyFunction<void()> Publish);
		// Publish only this pass. Async raster callbacks may still be recording after Execute.
		RENDERCORE_API void WaitForPassRecording(FRDGPassHandle Pass);
		RENDERCORE_API static auto GetRenderPassInfo(FRHICommandListImmediate& Commands)
			-> std::shared_ptr<const FRHIParallelRenderPassInfo>;

		FRDGBuilder(const FRDGBuilder&) = delete;
		auto operator=(const FRDGBuilder&)
			-> FRDGBuilder& = delete;
		FRDGBuilder(FRDGBuilder&&) = delete;
		auto operator=(FRDGBuilder&&)
			-> FRDGBuilder& = delete;

		// Replaces all graph-wide policies while building. Omitted fields take their defaults.
		RENDERCORE_API auto Configure(const FRDGBuilderOptions& Options) -> void;

		// CPU setup may fill private outputs but cannot author graph declarations.
		// Inline work waits for prerequisites and returns an empty (completed) handle.
		auto AddSetupTask(TMoveOnlyFunction<void()> Task, bool bCondition = true,
			ERDGSetupTaskWaitPoint WaitPoint = ERDGSetupTaskWaitPoint::Compile) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), nullptr, {}, Tasks::ETaskPriority::Normal, bCondition, WaitPoint); }

		auto AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::ETaskPriority Priority, bool bCondition = true,
			ERDGSetupTaskWaitPoint WaitPoint = ERDGSetupTaskWaitPoint::Compile) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), nullptr, {}, Priority, bCondition, WaitPoint); }

		auto AddSetupTask(TMoveOnlyFunction<void()> Task, std::span<const Tasks::FTask> Prerequisites,
			Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal, bool bCondition = true,
			ERDGSetupTaskWaitPoint WaitPoint = ERDGSetupTaskWaitPoint::Compile) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), nullptr, Prerequisites, Priority, bCondition, WaitPoint); }

		auto AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::FPipe* Pipe,
			Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal, bool bCondition = true,
			ERDGSetupTaskWaitPoint WaitPoint = ERDGSetupTaskWaitPoint::Compile) -> Tasks::FTask
		{ return AddSetupTask(std::move(Task), Pipe, {}, Priority, bCondition, WaitPoint); }

		RENDERCORE_API auto AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::FPipe* Pipe,
			std::span<const Tasks::FTask> Prerequisites, Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal,
			bool bCondition = true, ERDGSetupTaskWaitPoint WaitPoint = ERDGSetupTaskWaitPoint::Compile) -> Tasks::FTask;

		RENDERCORE_API auto ContainsUniformBuffer(const void* Data) const -> bool;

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
		// Subsequent callbacks contribute until replaced or cleared. The counter must outlive recording.
		RENDERCORE_API auto SetDrawCounter(FRHIDrawCounter* Counter) -> void;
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
		RENDERCORE_API auto CreateSRV(FRDGBufferParameter Binding, EPixelFormat Format = EPixelFormat::Unknown) -> FRDGBufferSRVRef;
		RENDERCORE_API auto CreateUAV(FRDGBufferParameter Binding, EPixelFormat Format = EPixelFormat::Unknown) -> FRDGBufferUAVRef;
		// Projections run once after Resources setup tasks, before physical planning.
		RENDERCORE_API auto CreateBufferRange(FRDGBufferRef Buffer,
			TMoveOnlyFunction<FRDGBufferInterval()> Resolve) -> FRDGBufferParameter;
		RENDERCORE_API auto CreateBuffer(const FRDGBufferDesc& Desc, std::string_view Name,
			uint32 BytesPerElement, TMoveOnlyFunction<uint64()> NumElements,
			ERHIAccess FinalAccess = ERHIAccess::None) -> FRDGBufferRef;
		// Declares an exact TransferWrite range and owns the bytes until recording.
		RENDERCORE_API auto QueueBufferUpload(FRDGBufferRef Buffer,
			uint32 Offset, FByteView Data) -> FRDGPassHandle;
		RENDERCORE_API auto QueueBufferUploadOwned(FRDGBufferRef Buffer,
			uint32 Offset, FByteBuffer Data) -> FRDGPassHandle;
		RENDERCORE_API auto QueueBufferUploadOwned(FRDGBufferRef Buffer,
			uint32 Offset, TMoveOnlyFunction<FByteBuffer()> Data) -> FRDGPassHandle;
		// Resolve once after resource setup. The command retains the immutable
		// source independently of graph storage, including segmented uploads.
		RENDERCORE_API auto QueueBufferUploadPayload(FRDGBufferRef Buffer, uint32 Offset,
			TMoveOnlyFunction<std::shared_ptr<const FRHIBufferUploadData>()> Resolve) -> FRDGPassHandle;
		// Snapshots source bytes and declares one mip/slice upload. Partial writes
		// preserve existing contents; complete overwrites may discard them.
		RENDERCORE_API auto QueueTextureUpload(FRDGTextureRef Texture,
			uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& Region,
			uint32 SourcePitch, FByteView Data) -> FRDGPassHandle;
		RENDERCORE_API auto QueueTextureUpload(FRDGTextureRef Texture,
			uint32 MipIndex, const FUpdateTextureRegion3D& Region,
			uint32 SourceRowPitch, uint32 SourceDepthPitch, FByteView Data) -> FRDGPassHandle;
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
		// Requires prior stored writes or imported contents covering every byte.
		// Partial writes retain earlier producers; publication occurs only after success.
		RENDERCORE_API auto QueueBufferExtraction(FRDGBufferRef Buffer,
			FBufferRHIRef* Destination, ERHIAccess FinalAccess) -> void;

		// 2. Allocate and fill typed parameters, then share them read-only with passes.
		template<typename ParameterStruct>
		requires CRDGParameters<ParameterStruct>
		auto AllocParameters() -> TRDGParametersRef<ParameterStruct>;

		template<CRDGParameters T>
		auto CreateUniformBuffer(const T& Values) -> TRDGUniformBufferRef<T>
		{
			auto Storage = AllocParameters<T>();
			Storage.Get() = Values;
			TRDGUniformBufferRef<T> Ref;
			Ref.Data = Storage.Data;
			RegisterUniformBuffer(Ref.Data, *T::GetRDGParametersMetadata());
			return Ref;
		}

		// Owned-list callbacks must support concurrent recording and close their own render passes.
		template<typename ParameterStruct, typename ExecuteFunction>
		requires CRDGParameters<ParameterStruct>
			&& (RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>
				|| RDGPrivate::CPassRecorder<ExecuteFunction>)
		auto AddPass(FRDGEventName Name, ERDGPassType Type,
			const TRDGParametersRef<ParameterStruct>& Parameters, ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle;
		// Optional scheduling policy and explicit dependencies.
		// The graph opens/closes the native raster pass on the callback's list. Only immediate passes can merge.
		template<typename ParameterStruct, typename ExecuteFunction>
		requires CRDGParameters<ParameterStruct>
			&& (std::invocable<ExecuteFunction&, FRHICommandListImmediate&, const ParameterStruct&>
			|| std::invocable<ExecuteFunction&, FRHICommandListImmediate&>)
		auto AddRasterPass(FRDGEventName Name, const TRDGParametersRef<ParameterStruct>& Parameters,
			ExecuteFunction&& ExecuteCallback, const FRDGRasterPassOptions& Options = {}) -> FRDGPassHandle;

		// Building only: Producer must precede Consumer in this builder. Retaining
		// Consumer retains Producer. Independent CPU recording callbacks may overlap.
		RENDERCORE_API auto AddPassDependency(FRDGPassHandle Producer,
			FRDGPassHandle Consumer) -> void;
		RENDERCORE_API auto MarkPassRoot(FRDGPassHandle Pass,
			std::string_view Reason = "side-effect") -> void;
		// Prefer dispatch after this pass closes its submission batch.
		RENDERCORE_API auto AddDispatchHint(FRDGPassHandle Pass) -> void;
		// Eligibility is an author declaration; enabling the policy does not imply
		// that an independent physical queue is available during execution.
		RENDERCORE_API auto SetPassAsyncComputeEligible(FRDGPassHandle Pass, bool bEligible = true) -> void;

		// 3. Compile, prepare, record, and publish outputs in one execution.
		RENDERCORE_API auto Execute(FRHICommandListImmediate& CommandList,
			FRDGResourceAllocator* Allocator = nullptr) noexcept -> void;
		// 4. Inspect lifecycle and diagnostics.
		RENDERCORE_API auto GetState() const -> ERDGBuilderState;
		// Successful terminal join of every using queue; absent before success.
		// Persistent external-resource owners use it to retire logical allocations.
		RENDERCORE_API auto GetGPUCompletion() const -> FRHIGPUSyncPointRef;
		RENDERCORE_API auto HasCompiledPlan() const -> bool;
		RENDERCORE_API auto GetPasses() const -> std::span<const FRDGCompiledPass>;
		// Available after recording for retained passes belonging to this graph.
		RENDERCORE_API auto GetPassQueueInfo(FRDGPassHandle Pass) const -> std::optional<FRDGPassQueueInfo>;
		RENDERCORE_API auto GetFinalBarriers() const -> const FRDGBarrierBatch&;
		RENDERCORE_API auto GetExecutionPlan() const -> const FRDGExecutionPlan&;
		RENDERCORE_API auto GetStatistics() const -> FRDGStatistics;
		// Owning pointer-free snapshots survive builder destruction.
		// Opt in before declaring passes. Capture only copies data collected by this graph.
		RENDERCORE_API void BeginCapture();
		auto IsCaptureEnabled() const -> bool { return Diagnostics != nullptr; }
		RENDERCORE_API auto Capture() const -> FRDGCapture;

	private:
		RENDERCORE_API auto SetRasterPass(FRDGPassHandle Pass, const FRDGRasterPassOptions& Options) -> void;
		auto GetTextureUploadDesc(FRDGTextureRef Texture) -> const FRHITextureDesc&;
		friend RENDERCORE_API auto AddCopyBufferPass(FRDGBuilder&, std::string_view, FRDGBufferParameter, FRDGBufferParameter) -> FRDGPassHandle;
		auto ValidateBufferView(const FRDGBufferView* View, EBufferUsageFlags AllowedUsage) -> void;
		auto DeclareBuffer(const FRDGBufferDesc& Desc, std::string_view Name, ERHIAccess FinalAccess) -> FRDGBuffer*;
		auto ValidateTextureView(FRDGTextureRef Texture, const FRHITextureSubresourceRange& Range,
			ETextureCreateFlags RequiredUsage) -> void;
		auto QueueTextureUploadData(FRDGTextureRef Texture,
			std::shared_ptr<const FRHITextureUploadData> Data) -> FRDGPassHandle;
		auto QueueBufferUploadData(FRDGBufferParameter Binding,
			const std::shared_ptr<const FRHIBufferUploadData>* Data) -> FRDGPassHandle;
		friend class FRDGBuilderTestAccessor;
		friend class FRDGPassResources;
		friend class FRDGParameterStruct;
		RENDERCORE_API auto RequireBuilding() const -> void;
		auto WaitForParallelSetupTasks(ERDGSetupTaskWaitPoint WaitPoint) -> void;
		// Test-only runtime evidence in logical batch order, never a graph-success proof.
		RENDERCORE_API auto GetSubmissionSyncPoints() const -> std::span<const FRHIGPUSyncPointRef>;
		auto Compile(const FRHIQueueCapabilities* Queues, const FRDGResourceAllocator* Allocator,
			uint32 MinAliasBufferBytes = 0) -> std::expected<void, std::string>;
		void CollectDiagnostics();
		RENDERCORE_API auto CompileForTesting(const FRHIQueueCapabilities* Queues,
			const FRDGResourceAllocator* Allocator) -> std::expected<RDGPrivate::EQueueMode, std::string>;
		auto Record(FRHICommandListImmediate& CommandList,
			FRDGResourceAllocator* Allocator) -> void;
		struct FExecutionContext;
		RENDERCORE_API auto RegisterUniformBuffer(const void* Data, const FRDGParametersMetadata& Type) -> void;
		RENDERCORE_API auto AllocObjectStorage(size_t Size, size_t Alignment) -> void*;
		RENDERCORE_API auto RegisterObjectDestructor(void* Object, void (*Destroy)(void*)) -> void;
		void FinishAsyncRecording();
		auto AcquireResource(FExecutionContext& Context, uint32 ResourceId) -> void;
		auto AcquireBacking(FExecutionContext& Context, const FRDGAllocationRequest& Request) -> void;
		auto ReleaseResource(FExecutionContext& Context, uint32 ResourceId) -> void;
		auto PrepareHandoffs(FExecutionContext& Context, const FRDGSubmissionBatch* Producer) -> void;
		auto PrepareExecution(FExecutionContext& Context,
			FRDGResourceAllocator* Allocator) -> void;
		auto RecordPasses(FRHICommandListImmediate& CommandList,
			FExecutionContext& Context) -> void;
		auto PublishExtractions(FExecutionContext& Context) -> void;
		struct FCompiledState;
		struct FDiagnostics;
		std::unique_ptr<FDiagnostics> Diagnostics;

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

		template<FRDGPass::EMode Mode, typename ParameterStruct, typename ExecuteFunction>
		auto AddPassInternal(FRDGEventName Name, ERDGPassType Type,
			const TRDGParametersRef<ParameterStruct>& Parameters, ExecuteFunction&& Callback) -> FRDGPassHandle;
		RENDERCORE_API auto PreparePass(FRDGEventName Name, ERDGPassType Type, const void* Parameters,
			size_t AllocationIndex, const std::shared_ptr<void>& Lifetime,
			size_t PassSize, size_t PassAlignment) -> FRDGPass::FInitializer;
		auto VisualizePassOutputs(const FRDGPass& Pass) -> void;
		RENDERCORE_API auto AddParameterizedPass(FRDGPass* Pass) -> FRDGPassHandle;
		RENDERCORE_API auto AllocateParameterStorage(size_t Size, size_t Alignment,
			const FRDGParameterLayout& Layout,
			void (*Destroy)(const void*), std::weak_ptr<void>& OutLifetime,
			size_t& OutAllocationIndex) -> void*;
		RENDERCORE_API auto MarkParameterStorageConstructed(size_t AllocationIndex) -> void;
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
