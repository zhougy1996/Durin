#include "Backend/RHICreation.h"
#include "RHITextureReference.h"
#include "Tasks/TaskScheduler.h"
#include "DynamicRHI.h"
#include "Backend/RHIValidation.h"
#include "PipelineStateCache.h"

#include "RHICommandList.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	namespace
	{
		// A state can be requested by several passes. Keep only live identities,
		// so an editor session can discard material permutations after a reload.
		template<typename TState, typename TInitializer>
		auto CreateFixedState(const TInitializer& Initializer) -> std::shared_ptr<const TState>
		{
			static const auto Default = std::make_shared<const TState>(TInitializer{});
			if (Initializer == Default->GetInitializer()) return Default;
			static std::mutex Mutex;
			static std::vector<std::weak_ptr<const TState>> States;
			std::lock_guard Lock(Mutex);
			for (auto It = States.begin(); It != States.end();)
			{
				if (auto State = It->lock())
				{
					if (State->GetInitializer() == Initializer) return State;
					++It;
				}
				else It = States.erase(It);
			}
			auto State = std::make_shared<const TState>(Initializer);
			States.emplace_back(State);
			return State;
		}
	}

	auto FDynamicRHI::RHICreateBlendState(const FBlendStateInitializerRHI& Initializer) -> FBlendStateRHIRef
	{
		return CreateFixedState<FRHIBlendState>(Initializer);
	}

	auto RHICreateBlendState(const FBlendStateInitializerRHI& Initializer) -> FBlendStateRHIRef
	{
		if (GDynamicRHI) return GDynamicRHI->RHICreateBlendState(Initializer);
		return CreateFixedState<FRHIBlendState>(Initializer);
	}

	auto FDynamicRHI::RHICreateRasterizerState(const FRasterizerStateInitializerRHI& Initializer) -> FRasterizerStateRHIRef
	{
		return CreateFixedState<FRHIRasterizerState>(Initializer);
	}

	auto RHICreateRasterizerState(const FRasterizerStateInitializerRHI& Initializer) -> FRasterizerStateRHIRef
	{
		if (GDynamicRHI) return GDynamicRHI->RHICreateRasterizerState(Initializer);
		return CreateFixedState<FRHIRasterizerState>(Initializer);
	}

	auto FDynamicRHI::RHICreateDepthStencilState(const FDepthStencilStateInitializerRHI& Initializer) -> FDepthStencilStateRHIRef
	{
		return CreateFixedState<FRHIDepthStencilState>(Initializer);
	}

	auto RHICreateDepthStencilState(const FDepthStencilStateInitializerRHI& Initializer) -> FDepthStencilStateRHIRef
	{
		if (GDynamicRHI) return GDynamicRHI->RHICreateDepthStencilState(Initializer);
		return CreateFixedState<FRHIDepthStencilState>(Initializer);
	}

	FDynamicRHI::FDynamicRHI() = default;
	FDynamicRHI::~FDynamicRHI() = default;


	const FRHIQueueCapabilities& FDynamicRHI::RHIGetQueueCapabilities() const
	{
		static const FRHIQueueCapabilities Unsupported;
		return Unsupported;
	}

	auto FDynamicRHI::RHITryCreateTransientTextureRoot(FRHICommandListBase& Commands,
		const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef
	{
		if (!RHISupportsTransientAliasing() || Desc.Aliasing != ERHITransientAliasing::Enabled) return {};
		return RHICreateTexture(Commands, Desc);
	}

	auto FDynamicRHI::RHITryCreateTransientBufferRoot(FRHICommandListImmediate& Commands,
		const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef
	{
		if (!RHISupportsTransientAliasing() || Desc.Aliasing != ERHITransientAliasing::Enabled) return {};
		return RHICreateBuffer(Commands, Desc);
	}

	auto FDynamicRHI::RHICreateAliasedTexture(const FRHITextureCreateDesc&, FRHITexture*) noexcept -> FTextureRHIRef
	{
		RHITerminateOnFailure("aliased texture creation", "transient aliasing unsupported");
	}
	auto FDynamicRHI::RHICreateAliasedBuffer(const FRHIBufferCreateDesc&, FRHIBuffer*) noexcept -> FBufferRHIRef
	{
		RHITerminateOnFailure("aliased buffer creation", "transient aliasing unsupported");
	}

	auto FDynamicRHI::RHICreateTransition(FRHITransitionDesc Desc)
		-> std::shared_ptr<FRHITransition>
	{
		const auto& Queues = RHIGetQueueCapabilities();
		if (!Desc.IsSupported(Queues)) return {};
		return std::shared_ptr<FRHITransition>(new FRHITransition(std::move(Desc), Queues));
	}

	auto FDynamicRHI::RHIGetCompletionStatus(const FRHIGPUSyncPointRef&) const
		-> ERHIGPUSubmissionState
	{
		return ERHIGPUSubmissionState::Invalid;
	}

	auto FDynamicRHI::RHIWaitForCompletion(const FRHIGPUSyncPointRef&, uint64)
		-> ERHIGPUWaitResult
	{
		return ERHIGPUWaitResult::Invalid;
	}

	auto FDynamicRHI::RHIGetPipelineStateCache() -> FRHIPipelineStateCache*
	{
		return PipelineStateCache.get();
	}

	auto FDynamicRHI::InitializePipelineStateCache(const FRHICapabilities& DeviceCapabilities, FRHIPipelineCompileBackend Backend) -> void
	{
		check(!PipelineStateCache);
		// Hosts without Core workers use synchronous native pipeline creation.
		if (IsTaskSchedulerRunning())
			PipelineStateCache = std::make_unique<FRHIPipelineStateCache>(DeviceCapabilities, std::move(Backend));
	}

	auto FDynamicRHI::RHIGetPipelineCreationStatistics() const -> FRHIPipelineCreationStatistics
	{
		return PipelineStateCache ? PipelineStateCache->GetStatistics() : FRHIPipelineCreationStatistics{};
	}

	auto FDynamicRHI::RHICollectCompletedResources() -> void
	{
		GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
			RHIFlushDeferredResources();
		});
	}

	auto FormatRHIDiagnosticSnapshot(
		const FRHIDiagnosticSnapshot& S) -> std::string
	{
		return std::format(
			"availability(requested={},debugUtils={},validation={},messenger={}) "
			"executor(commands={},pendingBatches={},pendingBytes={}) "
			"completion(submitted={},completed={},pending={},buffers={},failed={},latencyNs={},maxNs={},retirement={}/{}/{}/{}) "
			"memory(heap0Bytes={},uploads={},readbacks={},waits={},waitNs={}) "
			"pipelines(graphicsCreated={},graphicsHits={},computeCreated={},computeHits={}) "
			"messages(total={},warning={},error={}) "
			"naming(attempts={},failures={},labels={}/{},active={}) "
			"timing(pages={},live={},pending={},ready={},invalid={},exhaustion={},failures={})",
			S.Availability.bRequested, S.Availability.bDebugUtilsActive,
			S.Availability.bValidationLayerActive, S.Availability.bMessengerActive,
			S.Executor.RecordedCommandCount, S.Executor.PendingBatchCount,
			S.Executor.PendingPayloadBytes, S.Completion.LastSubmittedToken,
			S.Completion.CompletedToken, S.Completion.PendingSubmissions,
			S.Completion.CompletedCommandBuffers, S.Completion.FailedCommandBuffers,
			S.Completion.CompletionLatencyNanoseconds, S.Completion.MaxCompletionLatencyNanoseconds,
			S.Memory.RetirementPendingCount,
			S.Memory.RetirementHighWater,
			S.Memory.RetirementReleasedCount,
			S.Memory.RetirementMaxTokenLag,
			S.Memory.Heaps[0].UsageBytes, S.Memory.UploadBytes, S.Memory.ReadbackBytes,
			S.Memory.GPUWaitCount, S.Memory.GPUWaitNanoseconds,
			S.PipelineCache.GraphicsPipelines.NativeCreations, S.PipelineCache.GraphicsPipelines.Hits,
			S.PipelineCache.ComputePipelines.NativeCreations, S.PipelineCache.ComputePipelines.Hits,
			S.Messages.Total, S.Messages.Warning, S.Messages.Error,
			S.Naming.NamingAttempts, S.Naming.NamingFailures,
			S.Naming.LabelBegins, S.Naming.LabelEnds,
			S.Naming.ActiveRegionDepth, S.Timing.AllocatedPages,
			S.Timing.LiveIntervals, S.Timing.PendingIntervals,
			S.Timing.ReadyIntervals, S.Timing.InvalidResultCount, S.Timing.ExhaustionCount,
			S.Timing.AllocationFailureCount);
	}

	auto FDynamicRHI::RHICreateGPUTimingQuery() noexcept -> TRefCountPtr<FRHIGPUTimingQuery>
	{
		return nullptr;
	}

	auto FDynamicRHI::RHIGetGPUTimingResult(
		const FRHIGPUTimingQuery* Query) const -> FRHIGPUTimingResult
	{
		return Query ? Query->GetResult() : FRHIGPUTimingResult{};
	}

	auto FDynamicRHI::RHIGetDiagnosticSnapshot() const
		-> FRHIDiagnosticSnapshot
	{
		FRHIDiagnosticSnapshot Result;
		Result.Executor = GCommandListExecutor.GetStats();
		Result.PipelineCache = RHIGetPipelineCacheStatistics();
		Result.Memory = RHIGetMemoryStatistics();
		Result.Naming.InvalidRegionCount =
			FRHICommandListBase::GetInvalidDiagnosticRegionCount();
		return Result;
	}

	auto FDynamicRHI::RHIResetDiagnosticStatistics() -> void
	{
		RHIResetPipelineCacheStatistics();
		RHIResetMemoryStatistics();
		FRHICommandListBase::ResetInvalidDiagnosticRegionCount();
	}

	auto CreateShaderBufferView(FRHICommandListBase& RHICmdList, FRHIBuffer* Buffer, ERHIBindingType Type, uint64 Offset, uint64 Size, EPixelFormat Format)
		-> TRefCountPtr<FRHIView>
	{
		if (!Buffer || !IsBufferBinding(Type) || Format >= EPixelFormat::Count
			|| IsTexelBufferBinding(Type) != (Format != EPixelFormat::Unknown)) return {};
		const bool Raw = EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::ByteAddressBuffer);
		const uint32 Stride = IsTexelBufferBinding(Type) ? GetPixelFormatInfo(Format).BytesPerBlock : Raw ? 4 : Buffer->GetStride();
		if (!Stride || Size % Stride) return {};
		auto Request = IsBufferUAVBinding(Type) ? FRHIViewDesc::CreateBufferUAV() : FRHIViewDesc::CreateBufferSRV();
		using EType = FRHIViewDesc::EBufferType;
		Request.SetType(IsTexelBufferBinding(Type) ? EType::Typed : Raw ? EType::Raw : EType::Structured)
			.SetFormat(Format).SetOffsetInBytes(Offset).SetNumElements(Size / Stride);
		if (!Request.GetViewInfo(Buffer)) return {};
		if (Request.IsSRV())
			return GDynamicRHI ? GDynamicRHI->RHICreateShaderResourceView(RHICmdList, Buffer, Request)
				: FShaderResourceViewRHIRef(new FRHIShaderResourceView(Buffer, Request));
		return GDynamicRHI ? GDynamicRHI->RHICreateUnorderedAccessView(RHICmdList, Buffer, Request)
			: FUnorderedAccessViewRHIRef(new FRHIUnorderedAccessView(Buffer, Request));
	}

	auto FDynamicRHI::RHICreateShaderResourceView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FShaderResourceViewRHIRef
	{
		return new FRHIShaderResourceView(Resource, Desc);
	}

	auto FDynamicRHI::RHICreateUnorderedAccessView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FUnorderedAccessViewRHIRef
	{
		return new FRHIUnorderedAccessView(Resource, Desc);
	}

	auto FDynamicRHI::RHICreateUniformBufferView(
		FRHIBuffer* Buffer,
		const FRHIBufferViewDesc& Desc
	) noexcept -> TRefCountPtr<FRHIUniformBufferView>
	{
		if (Desc.Type != ERHIBufferViewType::Uniform || !ValidateBufferViewDesc(Buffer, Desc)) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		return new FRHIUniformBufferView(Buffer, Desc);
	}

	auto FRHITextureViewCache::GetOrCreateShaderView(FRHICommandListBase& RHICmdList, FRHITexture* Resource, const FRHIViewDesc& Desc) -> TRefCountPtr<FRHIView>
	{
		const auto Info = Desc.GetViewInfo(Resource);
		if (!Info) return {};
		std::lock_guard Lock(Mutex);
		for (const auto& View : ShaderViews)
			if (View->GetResource() == Resource && View->GetDesc() == *Info) return View;
		if (Desc.IsSRV())
			return ShaderViews.emplace_back(GDynamicRHI ? GDynamicRHI->RHICreateShaderResourceView(RHICmdList, Resource, Desc)
				: FShaderResourceViewRHIRef(new FRHIShaderResourceView(Resource, Desc)));
		return ShaderViews.emplace_back(GDynamicRHI ? GDynamicRHI->RHICreateUnorderedAccessView(RHICmdList, Resource, Desc)
			: FUnorderedAccessViewRHIRef(new FRHIUnorderedAccessView(Resource, Desc)));
	}

	FDynamicRHI* GDynamicRHI = nullptr;

	auto FDynamicRHI::RHIGetCapabilities() const -> const FRHICapabilities*
	{
		return Capabilities ? &*Capabilities : nullptr;
	}

	auto FDynamicRHI::RHICreateComputePipelineState(FName, const FComputePipelineStateInitializer&) noexcept -> TRefCountPtr<FRHIComputePipelineState>
	{
		RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
	}

	auto FDynamicRHI::RHIGetPipelineCacheStatistics() const
		-> FRHIPipelineCacheStatistics
	{
		return {};
	}

	auto FDynamicRHI::RHIResetPipelineCacheStatistics() -> void
	{
	}

	auto FDynamicRHI::RHIGetMemoryStatistics() const -> FRHIMemoryStatistics
	{
		return {};
	}

	auto FDynamicRHI::RHIResetMemoryStatistics() -> void
	{
	}

	auto FDynamicRHI::PublishCapabilities(FRHICapabilities InCapabilities) -> void
	{
		check(!Capabilities.has_value());
		check(InCapabilities.SupportedTextureDimensions != ERHITextureDimensionFlags::None);
		check(InCapabilities.MaxTextureDimension2D > 0);
		check(InCapabilities.MaxTextureDimensionCube > 0);
		check(InCapabilities.MaxTextureArrayLayers >= TextureCubeFaceCount);
		check(InCapabilities.ColorSampleCounts != ERHISampleCountFlags::None);
		check(InCapabilities.DepthSampleCounts != ERHISampleCountFlags::None);
		check(std::ranges::all_of(InCapabilities.MaxComputeWorkGroupCount,
			[](uint32 Limit) { return Limit > 0; }));
		Capabilities.emplace(std::move(InCapabilities));
	}

	auto FDynamicRHI::ClearCapabilities() -> void
	{
		Capabilities.reset();
	}

	auto FDynamicRHI::RHIUpdateTextureReference(
		FRHITextureReference* TextureReference,
		FRHITexture* NewTexture) -> void
	{
		check(TextureReference != nullptr);
		TextureReference->SetReferencedTexture_RenderThread(NewTexture);
	}

	auto FDynamicRHI::RHILockBuffer(
		FRHICommandListImmediate& RHICmdList,
		FRHIBuffer* Buffer,
		uint32 Offset,
		uint32 Size,
		EResourceLockMode LockMode) -> void*
	{
		return RHICmdList.LockBuffer(Buffer, Offset, Size, LockMode);
	}

	auto FDynamicRHI::RHIUnlockBuffer(
		FRHICommandListImmediate& RHICmdList,
		FRHIBuffer* Buffer) -> void
	{
		RHICmdList.UnlockBuffer(Buffer);
	}

	auto FDynamicRHI::RHIReadTexture2D(
		FRHICommandListImmediate& RHICmdList,
		FRHITexture* Texture,
		uint32 MipIndex,
		uint32 ArraySlice,
		FByteBuffer& OutData) -> bool
	{
		return RHICmdList.ReadTexture2D(
			Texture, MipIndex, ArraySlice, OutData);
	}

	auto FDynamicRHI::RHIBlockUntilGPUIdle() -> void
	{
		FRHICommandListImmediate::Get().BlockUntilGPUIdle();
	}
} // namespace Durin
