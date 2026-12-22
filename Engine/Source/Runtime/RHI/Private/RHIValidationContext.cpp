#include "Backend/RHIValidation.h"
#include "DynamicRHI.h"
#include "Templates/GuardValue.h"
#include "Backend/RHIShaderBufferBinding.h"

namespace Durin
{
#if ENABLE_RHI_VALIDATION
	// The native encoder keeps its tracker so barriers and finalization drain
	// the same ordered stream. Only independent encoders transfer ownership.
	class FValidationContext final : public IRHICommandContext
	{
		std::unique_ptr<IRHICommandContext> Owned;
		// Retain immutable layout metadata, never native pipelines or descriptor resources.
		std::shared_ptr<const FPipelineLayoutDesc> GraphicsLayout;
		std::shared_ptr<const FPipelineLayoutDesc> ComputeLayout;
		FName PassName;
		std::optional<FRHIRenderTargetLayout> PassLayout;

		void ValidateUniform(const FRHIShader& Shader, const FRHIShaderParameterResource& Parameter) const
		{
			if (Parameter.Type != ERHIBindingType::UniformBuffer && Parameter.Type != ERHIBindingType::UniformBufferDynamic)
				return;
			const auto& Slots = Shader.UniformRequirements;
			const auto Slot = std::ranges::find_if(Slots, [&](const auto& Item)
			{
				return Item.SetIndex == Parameter.SetIndex && Item.BindingIndex == Parameter.BindingIndex;
			});
			if (Slot == Slots.end()) return;

			uint64 Capacity, Offset, Size;
			RHI_VALIDATION_CHECK(Parameter.Resource);
			if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
			{
				Capacity = static_cast<const FRHIUniformBuffer*>(Parameter.Resource)->GetSize();
				Offset = Parameter.Offset;
				Size = Parameter.Size ? Parameter.Size : Capacity - std::min(Capacity, Offset);
			}
			else
			{
				RHI_VALIDATION_CHECK(IsBufferResource(Parameter.Resource) || Parameter.Resource->GetResourceType() == ERHIResourceType::BufferView);
				const auto [Buffer, Range] = ResolveShaderBufferBinding(Parameter);
				Capacity = Buffer->GetSize();
				Offset = Range.Offset;
				if (Parameter.Type == ERHIBindingType::UniformBufferDynamic) Offset += Parameter.Offset;
				Size = Range.Size;
			}
			RHI_VALIDATION_CHECKF((!Slot->ArraySize || Parameter.ArrayElement < Slot->ArraySize)
				&& Offset <= Capacity && Size && Size <= Capacity - Offset && Size >= Slot->MinimumSize,
				"SetShaderParameters invalid uniform range pass={} shader={} uniform={} set={} binding={} element={} offset={} required={} provided={} capacity={}",
				PassName.ToString(), Shader.ValidationEntryPoint, Slot->Name, Slot->SetIndex, Slot->BindingIndex,
				Parameter.ArrayElement, Offset, Slot->MinimumSize, Size, Capacity);
		}

		void ValidateIndirect(FRHIBuffer* Buffer, uint64 Offset, uint32 Size)
		{
			const auto Result = ValidateIndirectArgumentBuffer(Buffer, Offset, Size, true);
			RHI_VALIDATION_CHECKF(Result.has_value(), "Invalid indirect arguments: {}", ToString(Result.error()));
			WrappedContext->ValidateBufferAccess(Buffer, Offset, Size, ERHIAccess::IndirectArgumentRead,
				RHIValidation::EAccessCheck::Binding);
		}

		void LinkToContext(IRHICommandContext& Context)
		{
			require(!WrappedContext && !Context.WrappedContext && !Context.WrappingContext);
			if (Context.bDeferValidation) Context.ValidationTracker = std::make_unique<RHIValidation::FTracker>();
			WrappedContext = &Context;
			Context.WrappingContext = this;
			ExecutingPipeline = Context.GetPipeline();
		}

		void UnlinkFromContext()
		{
			require(WrappedContext && WrappedContext->WrappingContext == this);
			WrappedContext->WrappingContext = nullptr;
			WrappedContext = nullptr;
		}

	public:
		explicit FValidationContext(IRHICommandContext& Context) { LinkToContext(Context); }
		~FValidationContext() override
		{
			if (WrappedContext) UnlinkFromContext();
		}

		static auto Borrow(IRHICommandContext* Context) -> IRHICommandContext*
		{
			if (!Context || Context->WrappedContext) return Context;
			auto& Outer = Context->GetHighestLevelContext();
			if (&Outer != Context) return &Outer;
			// Default and physical queue contexts are confined to the replay owner.
			Context->ValidationContext = std::make_unique<FValidationContext>(*Context);
			return Context->ValidationContext.get();
		}

		static auto Own(std::unique_ptr<IRHICommandContext> Context,
			const FRHIParallelRenderPassState* Pass) -> std::unique_ptr<IRHICommandContext>
		{
			if (!Context) return {};
			auto Outer = std::make_unique<FValidationContext>(*Context);
			Outer->Owned = std::move(Context);
			if (Pass)
			{
				Outer->PassLayout = Pass->ValidationLayout;
				Outer->PassName = Pass->ValidationPassName;
			}
			return Outer;
		}

		static void Unwrap(std::unique_ptr<IRHICommandContext>& Context)
		{
			if (!Context) return;
			require(Context->WrappedContext);
			auto& Outer = static_cast<FValidationContext&>(*Context);
			require(Outer.Owned);
			auto Native = std::move(Outer.Owned);
			Outer.UnlinkFromContext();
			Context = std::move(Native);
		}

		auto RHISetComputePipelineState(FRHIComputePipelineState& State) -> void override
		{
			ComputeLayout = State.GetValidationLayout();
			WrappedContext->RHISetComputePipelineState(State);
		}

		auto RHIDispatch(uint32 X, uint32 Y, uint32 Z) -> void override
		{
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"Dispatch", PassName});
			WrappedContext->RHIDispatch(X, Y, Z);
		}

		auto RHIDispatchIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"DispatchIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDispatchIndirectArguments));
			WrappedContext->RHIDispatchIndirect(Buffer, Offset);
		}

		auto RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void override
		{
			WrappedContext->RHIPushConstants(StageFlags, Offset, Size, Data);
		}

		auto RHISetShaderParameters(FRHIShader* InShader,
			const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void override
		{
			if (InShader)
			{
				const auto Frequency = InShader->GetFrequency();
				const bool Compute = Frequency == EShaderFrequency::Compute;
				const auto& Layout = Compute ? ComputeLayout : GraphicsLayout;
				if (Layout)
				{
					const auto Stage = Compute ? EShaderStageFlags::Compute
						: Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
						: Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment
						: EShaderStageFlags::None;
					const auto Result = ValidateShaderParameterUpdate(*Layout, Stage, InResourceParameters);
					RHI_VALIDATION_CHECKF(Result, "Invalid shader parameter update: {} pass={} shader={}",
						ToString(Result.error()), PassName.ToString(), InShader->GetEntryPoint());
				}
				if (!InShader->UniformRequirements.empty())
					for (const auto& Parameter : InResourceParameters)
						ValidateUniform(*InShader, Parameter);
			}
			WrappedContext->RHISetShaderParameters(InShader, InResourceParameters);
		}

		auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override
		{
			WrappedContext->RHIBeginDiagnosticRegion(Name);
		}

		auto RHIEndDiagnosticRegion() -> void override
		{
			WrappedContext->RHIEndDiagnosticRegion();
		}

		auto RHIBeginGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
		{
			WrappedContext->RHIBeginGPUTimingQuery(Query);
		}

		auto RHIEndGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
		{
			WrappedContext->RHIEndGPUTimingQuery(Query);
		}

		auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
		{
			WrappedContext->RHISetReplayStorageOwner(std::move(Owner));
		}

		auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override
		{
			WrappedContext->RHIBeginGPUSubmission(Desc);
		}

		auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void override
		{
			WrappedContext->RHIEndGPUSubmission(Signal);
		}

		auto RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
		{
			WrappedContext->RHIReleaseQueueOwnership(Transfer);
		}

		auto RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
		{
			WrappedContext->RHIAcquireQueueOwnership(Transfer);
		}

		auto RHITransition(std::span<const FRHITransitionInfo> Infos) -> void override
		{
			WrappedContext->RHITransition(Infos);
		}

		auto RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) -> void override
		{
			WrappedContext->RHISetTrackedAccess(Infos);
		}

		auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void override
		{
			WrappedContext->RHIAliasingBarrier(Barrier);
		}

		auto RHIBeginTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			WrappedContext->RHIBeginTransition(Transition);
		}

		auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			WrappedContext->RHIEndTransition(Transition);
		}

	private:
		// Use the inner tracker so Vulkan barrier prefixes and the final tail keep their order.
		void CopyUse(FRHIBuffer* Buffer, uint64 Offset, uint64 Size, ERHIAccess Access, uint32 Index)
		{
			WrappedContext->ValidateBufferAccess(Buffer, Offset, Size, Access, RHIValidation::EAccessCheck::Exact, Index);
		}

		void CopyUse(FRHITexture* Texture, FRHITextureSubresourceRange Range, ERHIAccess Access, uint32 Index)
		{
			WrappedContext->ValidateTextureAccess(Texture, Range, Access, RHIValidation::EAccessCheck::Exact, Index);
		}

		void ValidateBufferTextureUses(FRHIBuffer* Buffer, FRHITexture* Texture,
			std::span<const FRHIBufferTextureCopyRegion> Regions, bool bUpload)
		{
			for (uint32 Index = 0; Index < Regions.size(); ++Index)
			{
				const auto& Region = Regions[Index];
				const auto Size = GetBufferTextureCopyFootprint(*Texture, Region);
				require(Size);
				const FRHITextureSubresourceRange Range{Region.TextureAspect, Region.TextureMip, 1,
					Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers};
				if (bUpload)
				{
					CopyUse(Buffer, Region.BufferOffset, *Size, ERHIAccess::TransferRead, Index);
					CopyUse(Texture, Range, ERHIAccess::TransferWrite, Index);
				}
				else
				{
					CopyUse(Texture, Range, ERHIAccess::TransferRead, Index);
					CopyUse(Buffer, Region.BufferOffset, *Size, ERHIAccess::TransferWrite, Index);
				}
			}
		}

	public:
		auto RHICopyBuffer(FRHIBuffer* Source,
			FRHIBuffer* Destination,
			std::span<const FRHIBufferCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateBufferCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyBuffer batch: {}", ToString(Valid.error()));
			for (uint32 Index = 0; Index < Regions.size(); ++Index)
			{
				const auto& Region = Regions[Index];
				CopyUse(Source, Region.SourceOffset, Region.Size, ERHIAccess::TransferRead, Index);
				CopyUse(Destination, Region.DestinationOffset, Region.Size, ERHIAccess::TransferWrite, Index);
			}
			WrappedContext->RHICopyBuffer(Source, Destination, Regions);
		}

		auto RHICopyBufferToTexture(FRHIBuffer* Source,
			FRHITexture* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateBufferToTextureCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyBufferToTexture batch: {}", ToString(Valid.error()));
			ValidateBufferTextureUses(Source, Destination, Regions, true);
			WrappedContext->RHICopyBufferToTexture(Source, Destination, Regions);
		}

		auto RHICopyTextureToBuffer(FRHITexture* Source,
			FRHIBuffer* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateTextureToBufferCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyTextureToBuffer batch: {}", ToString(Valid.error()));
			ValidateBufferTextureUses(Destination, Source, Regions, false);
			WrappedContext->RHICopyTextureToBuffer(Source, Destination, Regions);
		}

		auto RHICopyTexture(FRHITexture* Source,
			FRHITexture* Destination,
			std::span<const FRHITextureCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateTextureCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyTexture batch: {}", ToString(Valid.error()));
			for (uint32 Index = 0; Index < Regions.size(); ++Index)
			{
				const auto& Region = Regions[Index];
				CopyUse(Source, {Region.SourceAspect, Region.SourceMip, 1, Region.SourceFirstArrayLayer,
					Region.NumArrayLayers}, ERHIAccess::TransferRead, Index);
				CopyUse(Destination, {Region.DestinationAspect, Region.DestinationMip, 1, Region.DestinationFirstArrayLayer,
					Region.NumArrayLayers}, ERHIAccess::TransferWrite, Index);
			}
			WrappedContext->RHICopyTexture(Source, Destination, Regions);
		}

		auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void override
		{
			WrappedContext->RHIWriteBuffer(Buffer, Offset, Data);
		}

		auto RHIInitializeTexture(FRHITexture* Texture) -> void override
		{
			WrappedContext->RHIInitializeTexture(Texture);
		}

		auto RHIUpdateTexture2D(FRHITexture* Texture,
			uint32 MipIndex,
			uint32 ArraySlice,
			const FUpdateTextureRegion2D& UpdateRegion,
			uint32 SourcePitch,
			FByteView SourceData) -> void override
		{
			WrappedContext->RHIUpdateTexture2D(Texture, MipIndex, ArraySlice, UpdateRegion, SourcePitch, SourceData);
		}

		auto RHIUpdateTexture3D(FRHITexture* Texture,
			uint32 MipIndex,
			const FUpdateTextureRegion3D& UpdateRegion,
			uint32 SourceRowPitch,
			uint32 SourceDepthPitch,
			FByteView SourceData) -> void override
		{
			WrappedContext->RHIUpdateTexture3D(Texture, MipIndex, UpdateRegion, SourceRowPitch, SourceDepthPitch, SourceData);
		}

		auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override
		{
			return WrappedContext->RHIReadTexture2D(Texture, MipIndex, ArraySlice, OutData);
		}

		auto RHIEnqueueTextureReadback(FRHITexture* Texture,
			uint32 MipIndex,
			uint32 ArraySlice,
			std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
		{
			WrappedContext->RHIEnqueueTextureReadback(Texture, MipIndex, ArraySlice, std::move(Request));
		}

		auto RHIPollReadbacks() -> void override
		{
			WrappedContext->RHIPollReadbacks();
		}

		auto RHIEnqueueBufferReadback(FRHIBuffer* Buffer,
			uint32 Offset,
			uint32 Size,
			std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
		{
			WrappedContext->RHIEnqueueBufferReadback(Buffer, Offset, Size, std::move(Request));
		}

		auto RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void override
		{
			WrappedContext->RHIWaitForBufferReadback(Request);
		}

		auto RHIBlockUntilGPUIdle() -> void override
		{
			WrappedContext->RHIBlockUntilGPUIdle();
		}

		auto RHIGetQueueContext(FRHIQueueId Queue) -> IRHICommandContext* override
		{
			auto* Selected = WrappedContext->RHIGetQueueContext(Queue);
			return Selected == WrappedContext ? this : Borrow(Selected);
		}

		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
		{
			WrappedContext->RHIBeginFrame(Args);
		}

		auto RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			return WrappedContext->RHIFinalizeLocalCommands();
		}

		auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			return WrappedContext->RHIFinalizePendingCommands();
		}

		auto RHIGetCommandSubmission() -> IRHICommandSubmission& override
		{
			return WrappedContext->RHIGetCommandSubmission();
		}

		auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			return WrappedContext->RHIFinalizeBeforeBeginDrawingViewport();
		}

		auto RHIFinalizeForPresent(FRHIViewport* Viewport) -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			return WrappedContext->RHIFinalizeForPresent(Viewport);
		}

		auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			return WrappedContext->RHIFinalizeForEndFrame();
		}

		auto RHIEndFrame() -> void override
		{
			WrappedContext->RHIEndFrame();
			GraphicsLayout.reset();
			ComputeLayout.reset();
		}

		auto RHIBeginRenderPass(const FRHIRenderPassInfo& InInfo, FName InName) -> void override
		{
			RHI_VALIDATION_CHECK(!PassLayout);
			PassLayout = InInfo.RenderTargetLayout;
			PassName = InName;
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"BeginRenderPass", PassName});
			WrappedContext->RHIBeginRenderPass(InInfo, InName);
		}

		auto RHIEndRenderPass() -> void override
		{
			WrappedContext->RHIEndRenderPass();
			// A compatible PSO may be reused across passes. Its immutable layout
			// remains valid until the next bind or frame boundary.
			PassLayout.reset();
			PassName = {};
		}

		auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void override
		{
			WrappedContext->RHIBeginDrawingViewport(InViewport, InRenderTargetRHI);
		}

		auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void override
		{
			WrappedContext->RHIEndDrawingViewport(InViewport, bInPresent, bInLockToVsync);
		}

		auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void override
		{
			WrappedContext->RHISetViewport(InMinX, InMinY, InMinZ, InMaxX, InMaxY, InMaxZ);
		}

		auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void override
		{
			WrappedContext->RHISetScissor(InMinX, InMinY, InWidth, InHeight);
		}

		auto RHISetDepthBias(float InConstantFactor, float InClamp, float InSlopeFactor) -> void override
		{
			WrappedContext->RHISetDepthBias(InConstantFactor, InClamp, InSlopeFactor);
		}

		auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void override
		{
			RHI_VALIDATION_CHECKF(!PassLayout || InGraphicsPipelineState.IsCompatibleWithPass(*PassLayout),
				"SetGraphicsPipelineState incompatible render targets pass={}", PassName.ToString());
			GraphicsLayout = InGraphicsPipelineState.GetValidationLayout();
			WrappedContext->RHISetGraphicsPipelineState(InGraphicsPipelineState);
		}

		auto RHIBindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void override
		{
			WrappedContext->RHIBindVertexBuffer(StreamIndex, VertexBuffer, Offset);
		}

		auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void override
		{
			WrappedContext->RHIBindIndexBuffer(IndexBuffer, Offset);
		}

		auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override
		{
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"Draw", PassName});
			WrappedContext->RHIDraw(Arguments);
		}

		auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
		{
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"DrawIndexed", PassName});
			WrappedContext->RHIDrawIndexed(Arguments);
		}

		auto RHIDrawIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"DrawIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDrawIndirectArguments));
			WrappedContext->RHIDrawIndirect(Buffer, Offset);
		}

		auto RHIDrawIndexedIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"DrawIndexedIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDrawIndexedIndirectArguments));
			WrappedContext->RHIDrawIndexedIndirect(Buffer, Offset);
		}

		auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo& Info, FName Name)
			-> std::unique_ptr<FRHIParallelRenderPassState> override
		{
			TGuardValue Scope(WrappedContext->ValidationDiagnostic, RHIValidation::FDiagnostic{"BeginParallelRenderPass", Name});
			auto Pass = WrappedContext->RHIBeginParallelRenderPass(Info, Name);
			if (Pass)
			{
				Pass->ValidationLayout = Info.RenderTargetLayout;
				Pass->ValidationPassName = Name;
			}
			return Pass;
		}

		auto RHIEndParallelRenderPass(FRHIParallelRenderPassState& Pass,
			std::span<std::unique_ptr<IRHIPlatformRenderPassChild>> Children) -> void override
		{
			WrappedContext->RHIEndParallelRenderPass(Pass, Children);
		}
	};
#endif

	auto RHIValidation::WrapBorrowedContext(IRHICommandContext* Context) -> IRHICommandContext*
	{
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled()) return FValidationContext::Borrow(Context);
#endif
		return Context;
	}

	static auto WrapIndependentContext(std::unique_ptr<IRHICommandContext> Context,
		const FRHIParallelRenderPassState* Pass = nullptr)
		-> std::unique_ptr<IRHICommandContext>
	{
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled()) return FValidationContext::Own(std::move(Context), Pass);
#endif
		return Context;
	}

	auto FDynamicRHI::RHIGetDefaultContext() -> IRHICommandContext*
	{
		return RHIValidation::WrapBorrowedContext(RHIGetDefaultContextImpl());
	}

	auto FDynamicRHI::RHIGetCommandContext(ERHIPipeline Pipeline) noexcept -> std::unique_ptr<IRHICommandContext>
	{
		return WrapIndependentContext(RHIGetCommandContextImpl(Pipeline));
	}

	auto FDynamicRHI::RHIGetParallelCommandContext(const FRHIParallelRenderPassState& Pass) noexcept
		-> std::unique_ptr<IRHICommandContext>
	{
		return WrapIndependentContext(RHIGetParallelCommandContextImpl(Pass), &Pass);
	}

	auto FDynamicRHI::RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult
	{
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled())
		{
			FValidationContext::Unwrap(Args.Graphics);
			FValidationContext::Unwrap(Args.AsyncCompute);
		}
#endif
		return RHIFinalizeContextsImpl(std::move(Args));
	}
}
