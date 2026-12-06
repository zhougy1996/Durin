#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGAllocator.h"
#include "RDG/RDGDiagnostics.h"
#include "RDG/RDGExecution.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FRHIBufferUploadData;
	class FRHITextureUploadData;
	struct FRDGBuilderOptions final
	{
		bool bEnablePassCulling = false;
		bool bEnableAsyncCompute = false;
		bool bEnableTransientAliasing = false;
		FRDGBudget Budget{};
	};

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

		// Replaces all graph-wide policies while building. Omitted fields take their defaults.
		RENDERCORE_API auto Configure(const FRDGBuilderOptions& Options) -> void;

		// The existing handle-owner identity survives address reuse; it grants no resource access.
		RENDERCORE_API auto GetGraphId() const -> uint64;

		// 1. Declare graph resources, uploads, and outputs. No GPU work runs here.
		// Qualify subsequent resource and pass declarations for a repeated graph section.
		RENDERCORE_API auto SetNameScope(std::string_view Scope) -> void;
		RENDERCORE_API auto RegisterExternalTexture(const FTextureRHIRef& Texture,
			std::string_view Name, ERHIAccess InitialAccess,
			ERHIAccess FinalAccess) -> FRDGTextureRef;
		RENDERCORE_API auto CreateTexture(const FRDGTextureDesc& Desc,
			std::string_view Name,
			ERHIAccess FinalAccess = ERHIAccess::None)
			-> FRDGTextureRef;
		// Owned description snapshot; foreign or non-texture handles have no description.
		RENDERCORE_API auto GetTextureDesc(FRDGTextureRef Texture) const -> std::optional<FRHITextureDesc>;
		RENDERCORE_API auto CreateSRV(FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range) -> FRDGTextureSRVRef;
		RENDERCORE_API auto CreateUAV(FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range) -> FRDGTextureUAVRef;
		RENDERCORE_API auto RegisterExternalBuffer(const FBufferRHIRef& Buffer,
			std::string_view Name, ERHIAccess InitialAccess,
			ERHIAccess FinalAccess) -> FRDGBufferRef;
		// Borrow the existing graph identity without registering or changing its
		// access contract. Unknown/null buffers return an invalid handle.
		RENDERCORE_API auto CreateSRV(FRDGBufferRef Buffer, uint32 Offset, uint32 Size) -> FRDGBufferSRVRef;
		RENDERCORE_API auto CreateUAV(FRDGBufferRef Buffer, uint32 Offset, uint32 Size) -> FRDGBufferUAVRef;
		RENDERCORE_API auto FindExternalBuffer(FRHIBuffer* Buffer) const -> FRDGBufferRef;
		RENDERCORE_API auto CreateBuffer(const FRDGBufferDesc& Desc,
			std::string_view Name,
			ERHIAccess FinalAccess = ERHIAccess::None)
			-> FRDGBufferRef;
		// Declares an exact TransferWrite range and owns the bytes until recording.
		RENDERCORE_API auto QueueBufferUpload(FRDGBufferRef Buffer,
			uint32 Offset, FByteView Data) -> FRDGPassHandle;
		RENDERCORE_API auto QueueBufferUploadOwned(FRDGBufferRef Buffer,
			uint32 Offset, FByteBuffer Data) -> FRDGPassHandle;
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
		RENDERCORE_API auto CreateToken(std::string_view Name) -> FRDGTokenHandle;
		// Exports the complete resource through a terminal consumer. Every subresource
		// must have valid stored contents; Destination is published only after success.
		RENDERCORE_API auto QueueTextureExtraction(FRDGTextureRef Texture,
			FTextureRHIRef* Destination, ERHIAccess FinalAccess) -> void;
		// Requires prior stored writes or imported contents covering every byte.
		// Partial writes retain earlier producers; publication occurs only after success.
		RENDERCORE_API auto QueueBufferExtraction(FRDGBufferRef Buffer,
			FBufferRHIRef* Destination, ERHIAccess FinalAccess) -> void;
		template<typename T, typename... Args>
		requires std::constructible_from<T, Args...> && std::destructible<T>
		auto CreateValue(std::string_view Name, std::string_view StableTypeName,
			Args&&... ConstructorArgs) -> TRDGValueHandle<T>;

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
			Ref.Owner = GetGraphId();
			Ref.Data = Storage.Data;
			if (const auto* Type = T::GetRDGParametersMetadata(); Type->bResourceUniformBuffer)
				RegisterUniformBuffer(Ref.Data, *Type);
			return Ref;
		}

		template<typename ParameterStruct, typename ExecuteFunction>
		requires CRDGParameters<ParameterStruct>
			&& std::invocable<ExecuteFunction&, FRHICommandListImmediate&,
				const ParameterStruct&, const FRDGParameterResolver&>
			&& (!std::invocable<ExecuteFunction&, FRHICommandList&, const ParameterStruct&, const FRDGParameterResolver&>)
		auto AddPass(std::string_view Name, ERDGPassType Type,
			const TRDGParametersRef<ParameterStruct>& Parameters,
			ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle;
		// Records a complete pass into an owned list. No immediate-only operations
		// are available; render passes and diagnostic scopes must close in the callback.
		// The callback must support concurrent recording using immutable inputs
		// and declared values, without shared cache writes or owner-thread progress.
		template<typename ParameterStruct, typename ExecuteFunction>
		requires CRDGParameters<ParameterStruct>
			&& std::invocable<ExecuteFunction&, FRHICommandList&, const ParameterStruct&, const FRDGParameterResolver&>
		auto AddPass(std::string_view Name, ERDGPassType Type,
			const TRDGParametersRef<ParameterStruct>& Parameters, ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle;
		// Optional scheduling policy and explicit dependencies.
		// The graph opens/closes the native raster pass. The callback records its body only.
		template<typename ParameterStruct, typename ExecuteFunction>
		requires CRDGParameters<ParameterStruct>
			&& (std::invocable<ExecuteFunction&, FRHICommandListImmediate&, const ParameterStruct&, const FRDGParameterResolver&>
			|| std::invocable<ExecuteFunction&, FRHICommandListImmediate&>)
		auto AddRasterPass(std::string_view Name, const TRDGParametersRef<ParameterStruct>& Parameters,
			ExecuteFunction&& ExecuteCallback, const FRDGRasterPassOptions& Options = {}) -> FRDGPassHandle;

		// Building only: Producer must precede Consumer in this builder. Retaining
		// Consumer retains Producer. Invalid handles and backward dependencies are fatal here.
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
			FRDGAllocator* Allocator = nullptr) noexcept -> void;
		// Reads an executed producer's CPU result after successful command recording.
		// Does not retain culled passes or wait for GPU completion. The const reference
		// remains valid only while this builder exists.
		template<typename T>
		auto ReadValueAfterExecute(TRDGValueHandle<T> Handle) const -> const T&;
		// 4. Inspect lifecycle and diagnostics.
		RENDERCORE_API auto GetState() const -> ERDGBuilderState;
		// Successful terminal join of every using queue; absent before success.
		// Persistent external-resource owners use it to retire logical allocations.
		RENDERCORE_API auto GetGPUCompletion() const -> FRHIGPUSyncPointRef;
		RENDERCORE_API auto HasCompiledPlan() const -> bool;
		RENDERCORE_API auto GetPasses() const -> std::span<const FRDGCompiledPass>;
		// Available after recording for retained passes belonging to this graph.
		RENDERCORE_API auto GetPassQueueInfo(FRDGPassHandle Pass) const -> std::optional<FRDGPassQueueInfo>;
		// Uses the scheduled index from GetPasses(). Returns zero before recording.
		RENDERCORE_API auto GetRecordedDrawCount(uint32 PassIndex) const -> uint64;
		RENDERCORE_API auto GetDependencies() const -> std::span<const FRDGDependency>;
		RENDERCORE_API auto GetResourceLifetimes() const
			-> std::span<const FRDGResourceLifetime>;
		RENDERCORE_API auto GetCullingDecisions() const
			-> std::span<const FRDGCullingDecision>;
		RENDERCORE_API auto GetFinalBarriers() const -> const FRDGBarrierBatch&;
		RENDERCORE_API auto GetExecutionPlan() const -> const FRDGExecutionPlan&;
		RENDERCORE_API auto GetBudget() const -> const FRDGBudget&;
		RENDERCORE_API auto GetStatistics() const -> FRDGStatistics;
		// Detailed evidence is materialized on first inspection and cached outside the execution plan.
		// Owning pointer-free snapshots survive builder destruction.
		RENDERCORE_API auto Capture() const -> FRDGCapture;

	private:
		RENDERCORE_API auto SetRasterPass(FRDGPassHandle Pass, const FRDGRasterPassOptions& Options) -> void;
		auto GetTextureUploadDesc(FRDGTextureRef Texture) -> const FRHITextureDesc&;
		auto ValidateBufferView(FRDGBufferRef Buffer, uint32 Offset, uint32 Size, EBufferUsageFlags AllowedUsage) const -> void;
		auto ValidateTextureView(FRDGTextureRef Texture, const FRHITextureSubresourceRange& Range,
			ETextureCreateFlags RequiredUsage) -> void;
		auto QueueTextureUploadData(FRDGTextureRef Texture,
			std::shared_ptr<const FRHITextureUploadData> Data) -> FRDGPassHandle;
		auto QueueBufferUploadData(FRDGBufferRef Buffer, uint32 Offset,
			std::shared_ptr<const FRHIBufferUploadData> Data) -> FRDGPassHandle;
		// Raw declaration injection is restricted to native compiler fixtures.
		RENDERCORE_API auto AddTestPass(std::string_view Name, ERDGPassType Type,
			FRDGPassExecute Execute = {}) -> FRDGPassHandle;
		template<typename ParameterStruct>
		requires CRDGParameters<ParameterStruct>
		auto AddTestPass(std::string_view Name, ERDGPassType Type,
			const TRDGParametersRef<ParameterStruct>& Parameters,
			FRDGPassExecute Execute = {}) -> FRDGPassHandle;

		RENDERCORE_API auto UseTexture(FRDGPassHandle Pass,
			FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range, ERDGUse Use,
			ERHIAccess Access, bool bDiscard = false) -> void;
		RENDERCORE_API auto UseBuffer(FRDGPassHandle Pass,
			FRDGBufferRef Buffer, uint64 Offset, uint64 Size,
			ERDGUse Use, ERHIAccess Access,
			bool bDiscard = false) -> void;
		RENDERCORE_API auto UseColorAttachment(FRDGPassHandle Pass,
			FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range,
			ERHIRenderTargetLoadAction LoadAction,
			ERHIRenderTargetStoreAction StoreAction) -> void;
		RENDERCORE_API auto UseDepthStencilAttachment(FRDGPassHandle Pass,
			FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range,
			ERHIRenderTargetLoadAction LoadAction,
			ERHIRenderTargetStoreAction StoreAction) -> void;
		// Declares an attachment whose render-pass body performs its own RHI
		// entry/final layout transitions and publishes ResultAccess on exit.
		RENDERCORE_API auto UseManagedColorAttachment(FRDGPassHandle Pass,
			FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range,
			ERHIRenderTargetLoadAction LoadAction,
			ERHIRenderTargetStoreAction StoreAction,
			ERHIAccess ResultAccess) -> void;
		RENDERCORE_API auto UseManagedDepthStencilAttachment(FRDGPassHandle Pass,
			FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range,
			ERHIRenderTargetLoadAction LoadAction,
			ERHIRenderTargetStoreAction StoreAction,
			ERHIAccess ResultAccess) -> void;
		RENDERCORE_API auto UseManagedTexture(FRDGPassHandle Pass,
			FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range, ERDGUse Use,
			ERHIAccess EntryAccess, ERHIAccess ResultAccess,
			bool bDiscard = false) -> void;
		RENDERCORE_API auto UseToken(FRDGPassHandle Pass, FRDGTokenHandle Token,
			ERDGUse Use) -> void;
		template<typename T>
		auto UseValue(FRDGPassHandle Pass,
			TRDGValueHandle<T> Value, ERDGUse Use) -> void;

		friend class FRDGBuilderTestAccessor;
		friend class FRDGPassResources;
		RENDERCORE_API auto RequireBuilding() const -> void;
		// Test-only runtime evidence in logical batch order, never a graph-success proof.
		RENDERCORE_API auto GetSubmissionSyncPoints() const -> std::span<const FRHIGPUSyncPointRef>;
		auto Compile() -> std::expected<void, std::string>;
		auto EnsureDiagnostics() const -> void;
		RENDERCORE_API auto CompileForTesting() -> std::expected<void, std::string>;
		auto Record(FRHICommandListImmediate& CommandList,
			FRDGAllocator* Allocator) -> void;
		struct FExecutionContext;
		RENDERCORE_API auto RegisterUniformBuffer(const void* Data, const FRDGParametersMetadata& Type) -> void;
		auto AcquireResource(FExecutionContext& Context, uint32 ResourceId) -> void;
		auto BeginRasterPass(FRHICommandListImmediate& Commands, uint32 Index) -> void;
		auto AcquireBacking(FExecutionContext& Context, const FRDGAllocationRequest& Request) -> void;
		auto ReleaseResource(FExecutionContext& Context, uint32 ResourceId) -> void;
		auto PrepareHandoffs(FExecutionContext& Context, const FRDGSubmissionBatch* Producer) -> void;
		auto PrepareExecution(FExecutionContext& Context,
			FRDGAllocator* Allocator) -> void;
		auto RecordPasses(FRHICommandListImmediate& CommandList,
			FExecutionContext& Context) -> void;
		auto PublishExtractions(FExecutionContext& Context) -> void;
		struct FCompiledState;
		std::unique_ptr<const FCompiledState> Compiled;
		struct FDiagnostics;
		mutable std::unique_ptr<FDiagnostics> Diagnostics;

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

		struct FPassParameterDeclarations;
		auto CollectPassParameterDeclarations(const FRDGParameterLayout& Layout, const void* Parameters) const
			-> FPassParameterDeclarations;
		RENDERCORE_API auto AddParameterizedPass(std::string_view Name,
			ERDGPassType Type,
			const FRDGParameterLayout* Layout, void* Parameters, size_t AllocationIndex,
			std::shared_ptr<void> Lifetime,
			FRDGParameterizedPassExecute ParameterizedExecute, FRDGRecordingPassExecute RecordingExecute = {})
			-> FRDGPassHandle;
		// Validates test authority once and appends a complete texture declaration.
		auto DeclareTextureUse(FRDGPassHandle Pass, FRDGTextureRef Texture,
			const FRHITextureSubresourceRange& Range, ERDGUse Use,
			ERHIAccess Access, bool bDiscard, bool bStore = true,
			bool bPassManagedTransition = false,
			ERHIAccess ResultAccess = ERHIAccess::None) -> void;
		RENDERCORE_API auto RequireManualPass(FRDGPassHandle Pass) -> void;
		RENDERCORE_API auto AllocateParameterStorage(size_t Size, size_t Alignment,
			const FRDGParameterLayout* Layout,
			void (*Destroy)(void*), std::weak_ptr<void>& OutLifetime,
			size_t& OutAllocationIndex) -> void*;
		RENDERCORE_API auto MarkParameterStorageConstructed(size_t AllocationIndex) -> void;
		RENDERCORE_API auto AllocateValueStorage(std::string_view Name,
			std::string_view StableTypeName, const std::type_info* TypeIdentity, size_t Size,
			size_t Alignment, void (*Destroy)(void*), uint32& OutIndex) -> void*;
		RENDERCORE_API auto MarkValueStorageConstructed(uint32 ResourceIndex) -> void;
		RENDERCORE_API auto UseValueErased(FRDGPassHandle Pass, uint64 Owner,
			uint32 Index, const std::type_info* TypeIdentity, ERDGUse Use) -> void;
		RENDERCORE_API auto ResolveValueAfterExecute(uint64 Owner, uint32 Index,
			const std::type_info* TypeIdentity) const -> const void*;
		struct FState;
		std::unique_ptr<FState> State;
	};
} // namespace Durin

#include "RDG/RDGBuilder.inl"
