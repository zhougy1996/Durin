#include "Backend/RHIValidation.h"
#include "DynamicRHI.h"
#include "Templates/GuardValue.h"
#include "Backend/RHIShaderBufferBinding.h"

namespace Durin
{
#if ENABLE_RHI_VALIDATION
	class FValidationCommandBatch final : public IRHIPlatformCommandBatch
	{
	public:
		RHIValidation::FOperationList Operations;
		std::unique_ptr<IRHIPlatformCommandBatch> Native;

		static auto Wrap(RHIValidation::FOperationList Operations, std::unique_ptr<IRHIPlatformCommandBatch> Native)
			-> std::unique_ptr<IRHIPlatformCommandBatch>
		{
			if (!Native && Operations.empty()) return {};
			auto Batch = std::make_unique<FValidationCommandBatch>();
			Batch->Operations = std::move(Operations);
			Batch->Native = std::move(Native);
			return Batch;
		}
	};

	struct FValidationRenderPassChild final : IRHIPlatformRenderPassChild
	{
		RHIValidation::FOperationList Operations;
		std::unique_ptr<IRHIPlatformRenderPassChild> Native;
	};

	class FValidationSubmission final : public IRHICommandSubmission
	{
		IRHICommandSubmission& Inner;

	public:
		explicit FValidationSubmission(IRHICommandSubmission& Native) : Inner(Native) {}

		void Submit(FBatches Batches) override
		{
			// A gap ends this ready prefix. Validate it in chain order before native submission.
			size_t Count = 0;
			for (auto& Batch : Batches)
			{
				auto Owner = std::move(Batch);
				auto& Outer = static_cast<FValidationCommandBatch&>(*Owner);
				Outer.Operations.Replay();
				if (Outer.Native) Batches[Count++] = std::move(Outer.Native);
			}
			if (Count) Inner.Submit(Batches.first(Count));
		}
	};

	class FValidationContext final : public IRHICommandContext
	{
		friend class IRHICommandContext;
		friend class FValidationRHI;
		RHIValidation::FContextScope* Serial;
		RHIValidation::FTracker Independent;
		auto Tracker() -> RHIValidation::FTracker& { return Serial ? Serial->Tracker : Independent; }

		RHIValidation::FDiagnostic Diagnostic;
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

	public:
		explicit FValidationContext(IRHICommandContext& Context, RHIValidation::FContextScope* InSerial,
			const FRHIParallelRenderPassState* Pass = nullptr) : Serial(InSerial)
		{
			require(!Context.WrappedContext && !Context.WrappingContext);
			WrappedContext = &Context;
			Context.WrappingContext = this;
			ExecutingPipeline = Context.GetPipeline();
			if (Pass)
			{
				PassLayout = Pass->ValidationLayout;
				PassName = Pass->ValidationPassName;
			}
		}

		~FValidationContext() override
		{
			require(WrappedContext->WrappingContext == this);
			WrappedContext->WrappingContext = nullptr;
		}

		void ResetFrame()
		{
			GraphicsLayout.reset();
			ComputeLayout.reset();
		}

		auto RHISetComputePipelineState(FRHIComputePipelineState& State) -> void override
		{
			ComputeLayout = State.GetValidationLayout();
			WrappedContext->RHISetComputePipelineState(State);
		}

		auto RHIDispatch(uint32 X, uint32 Y, uint32 Z) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"Dispatch", PassName});
			WrappedContext->RHIDispatch(X, Y, Z);
		}

		auto RHIDispatchIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DispatchIndirect", PassName});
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
			Tracker().Transition(Infos, GetPipeline());
			WrappedContext->RHITransition(Infos);
		}

		auto RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) -> void override
		{
			for (const auto& Info : Infos)
			{
				const auto Whole = Info.Resource->GetResourceType() == ERHIResourceType::Buffer
					? FRHITransitionInfo::Whole(static_cast<FRHIBuffer*>(Info.Resource), Info.Access, Info.Access)
					: FRHITransitionInfo::Whole(static_cast<FRHITexture*>(Info.Resource), Info.Access, Info.Access);
				Tracker().AddOp(RHIValidation::FSetTrackedAccess{RHIValidation::FResourceIdentity(Whole),
					{Info.Access, Info.Pipelines}});
			}
			WrappedContext->RHISetTrackedAccess(Infos);
		}

		auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void override
		{
			WrappedContext->RHIAliasingBarrier(Barrier);
		}

		auto RHIBeginTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			Tracker().Transition(Transition->GetResolvedInfos(), GetPipeline(), RHIValidation::ETransitionPhase::Begin);
			WrappedContext->RHIBeginTransition(Transition);
		}

		auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			Tracker().Transition(Transition->GetResolvedInfos(), GetPipeline(), RHIValidation::ETransitionPhase::End);
			WrappedContext->RHIEndTransition(Transition);
		}

	private:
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
			if (Selected == WrappedContext) return this;
			require(Serial || !Selected);
			return Selected ? Serial->Get(Selected) : nullptr;
		}

		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
		{
			WrappedContext->RHIBeginFrame(Args);
		}

		auto RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeLocalCommands());
		}

		auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizePendingCommands());
		}

		auto RHIGetCommandSubmission() -> IRHICommandSubmission& override
		{
			require(Serial);
			if (!Serial->Submission)
				Serial->Submission = std::make_unique<FValidationSubmission>(WrappedContext->RHIGetCommandSubmission());
			return *Serial->Submission;
		}

		auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeBeforeBeginDrawingViewport());
		}

		auto RHIFinalizeForPresent(FRHIViewport* Viewport) -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeForPresent(Viewport));
		}

		auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeForEndFrame());
		}

		auto RHIEndFrame() -> void override
		{
			WrappedContext->RHIEndFrame();
			ResetFrame();
		}

		auto RHIBeginRenderPass(const FRHIRenderPassInfo& InInfo, FName InName) -> void override
		{
			RHI_VALIDATION_CHECK(!PassLayout);
			PassLayout = InInfo.RenderTargetLayout;
			PassName = InName;
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"BeginRenderPass", PassName});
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
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"Draw", PassName});
			WrappedContext->RHIDraw(Arguments);
		}

		auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DrawIndexed", PassName});
			WrappedContext->RHIDrawIndexed(Arguments);
		}

		auto RHIDrawIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DrawIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDrawIndirectArguments));
			WrappedContext->RHIDrawIndirect(Buffer, Offset);
		}

		auto RHIDrawIndexedIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DrawIndexedIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDrawIndexedIndirectArguments));
			WrappedContext->RHIDrawIndexedIndirect(Buffer, Offset);
		}

		auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo& Info, FName Name)
			-> std::unique_ptr<FRHIParallelRenderPassState> override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"BeginParallelRenderPass", Name});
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
			std::vector<std::unique_ptr<IRHIPlatformRenderPassChild>> Native;
			Native.reserve(Children.size());
			for (auto& Child : Children)
				Native.push_back(std::move(static_cast<FValidationRenderPassChild&>(*Child).Native));

			// Publish only accepted children, in execution order regardless of worker completion.
			WrappedContext->RHIEndParallelRenderPass(Pass, Native);
			for (auto& Child : Children)
				Tracker().Append(std::move(static_cast<FValidationRenderPassChild&>(*Child).Operations));
		}
	};

	void IRHICommandContext::FlushValidation()
	{
		if (auto* Outer = GetLowestLevelContext().WrappingContext)
			static_cast<FValidationContext&>(*Outer).Tracker().Finalize().Replay();
	}

	void IRHICommandContext::ValidateAccess(RHIValidation::FResourceIdentity Identity, ERHIAccess Access,
		RHIValidation::EAccessCheck Mode, uint32 CopyRegion)
	{
		auto& Outer = static_cast<FValidationContext&>(*WrappingContext);
		RHIValidation::FAssert Op{std::move(Identity), Access, GetPipeline(), Mode, CopyRegion, Outer.Diagnostic};
		Outer.Tracker().AddOp(std::move(Op));
	}

	void IRHICommandContext::RecordValidationTransfer(std::span<const FRHITransitionInfo> Infos,
		ERHIPipeline Pipeline, RHIValidation::ETransitionPhase Phase)
	{
		if (WrappingContext)
			static_cast<FValidationContext&>(*WrappingContext).Tracker().Transition(Infos, Pipeline, Phase);
	}

	void IRHICommandContext::RecordValidationAccess(const FRHIResourceRange& Range, ERHIAccess Access)
	{
		if (auto* Outer = GetLowestLevelContext().WrappingContext)
		{
			RHIValidation::FTransition Write{{}, GetPipeline(), RHIValidation::ETransitionPhase::Full};
			Write.Entries.push_back({RHIValidation::FResourceIdentity(Range), ERHIAccess::Discard, Access, true});
			static_cast<FValidationContext&>(*Outer).Tracker().AddOp(std::move(Write));
		}
	}

	class FValidationRHI final : public FDynamicRHI
	{
		std::unique_ptr<FDynamicRHI> Inner;
		RHIValidation::FContextScope Serial;

		static auto Decorate(FRecordingContext Slot, const FRHIParallelRenderPassState* Pass = nullptr)
			-> FRecordingContext
		{
			if (Slot.Native) Slot.Validation = std::make_unique<FValidationContext>(*Slot.Native, nullptr, Pass);
			return Slot;
		}

		static auto Seal(FRecordingContext& Slot) -> RHIValidation::FOperationList
		{
			if (!Slot.Validation) return {};
			auto List = static_cast<FValidationContext&>(*Slot.Validation).Tracker().Finalize();
			Slot.Validation.reset();
			return List;
		}

	public:
		explicit FValidationRHI(std::unique_ptr<FDynamicRHI> Device) : Inner(std::move(Device)) {}

		auto GetNativeRHI() -> FDynamicRHI& override { return *Inner; }

		void Shutdown() override
		{
			Serial.Tracker = {};
			Serial.Submission.reset();
			Serial.Contexts.clear();
			Inner->Shutdown();
		}

		void RHIEndFrame() override
		{
			Inner->RHIEndFrame();
			for (auto& Context : Serial.Contexts) static_cast<FValidationContext&>(*Context).ResetFrame();
		}

		auto RHIGetDefaultContext() -> IRHICommandContext* override
		{
			return Serial.Get(Inner->RHIGetDefaultContext());
		}

		auto RHIGetCommandContext(ERHIPipeline Pipeline) noexcept -> FRecordingContext override
		{
			return Decorate(Inner->RHIGetCommandContext(Pipeline));
		}

		auto RHIGetParallelCommandContext(const FRHIParallelRenderPassState& Pass) noexcept -> FRecordingContext override
		{
			return Decorate(Inner->RHIGetParallelCommandContext(Pass), &Pass);
		}

		auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
		{
			// Native finalize may destroy or reuse the encoder immediately.
			auto Graphics = Seal(Args.Graphics);
			auto Compute = Seal(Args.AsyncCompute);
			auto Result = Inner->RHIFinalizeContexts(std::move(Args));
			if (Result.RenderPassChild)
			{
				auto Child = std::make_unique<FValidationRenderPassChild>();
				Child->Operations = std::move(Graphics);
				Child->Native = std::move(Result.RenderPassChild);
				Result.RenderPassChild = std::move(Child);
			}
			else
				Result.Graphics = FValidationCommandBatch::Wrap(std::move(Graphics), std::move(Result.Graphics));
			Result.AsyncCompute = FValidationCommandBatch::Wrap(std::move(Compute), std::move(Result.AsyncCompute));
			return Result;
		}

		auto Init(ERHIInitializationMode Mode) -> void override
		{
			return Inner->Init(Mode);
		}

		auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override
		{
			return Inner->RHIGetQueueCapabilities();
		}

		auto RHICreateQueueTransfer(const FRHIQueueTransferDesc& Desc) -> std::shared_ptr<FRHIQueueTransfer> override
		{
			return Inner->RHICreateQueueTransfer(Desc);
		}

		auto RHICreateTransition(FRHITransitionDesc Desc)
			-> std::shared_ptr<FRHITransition> override
		{
			return Inner->RHICreateTransition(std::move(Desc));
		}

		auto RHIGetCompletionStatus(const FRHIGPUSyncPointRef& SyncPoint) const
			-> ERHIGPUSubmissionState override
		{
			return Inner->RHIGetCompletionStatus(SyncPoint);
		}

		auto RHIWaitForCompletion(const FRHIGPUSyncPointRef& SyncPoint,
			uint64 TimeoutNanoseconds) -> ERHIGPUWaitResult override
		{
			return Inner->RHIWaitForCompletion(SyncPoint, TimeoutNanoseconds);
		}

		auto RHIGetCapabilities() const -> const FRHICapabilities* override
		{
			return Inner->RHIGetCapabilities();
		}

		auto RHICreateUniformBuffer(const FRHIUniformBufferLayout& Layout,
			ERHIBufferLifetimeUsage Usage, FByteView InitialData,
			std::span<FRHIResource* const> References) -> TRefCountPtr<FRHIUniformBuffer> override
		{
			return Inner->RHICreateUniformBuffer(Layout, Usage, InitialData, References);
		}

		auto RHIGetPipelineCacheStatistics() const
			-> FRHIPipelineCacheStatistics override
		{
			return Inner->RHIGetPipelineCacheStatistics();
		}

		auto RHIResetPipelineCacheStatistics() -> void override
		{
			return Inner->RHIResetPipelineCacheStatistics();
		}

		auto RHIGetMemoryStatistics() const -> FRHIMemoryStatistics override
		{
			return Inner->RHIGetMemoryStatistics();
		}

		auto RHIResetMemoryStatistics() -> void override
		{
			return Inner->RHIResetMemoryStatistics();
		}

		auto RHIGetDiagnosticSnapshot() const
			-> FRHIDiagnosticSnapshot override
		{
			return Inner->RHIGetDiagnosticSnapshot();
		}

		auto RHIResetDiagnosticStatistics() -> void override
		{
			return Inner->RHIResetDiagnosticStatistics();
		}

		auto RHICreateGPUTimingQuery() noexcept -> TRefCountPtr<FRHIGPUTimingQuery> override
		{
			return Inner->RHICreateGPUTimingQuery();
		}

		auto RHIGetGPUTimingResult(
			const FRHIGPUTimingQuery* Query) const -> FRHIGPUTimingResult override
		{
			return Inner->RHIGetGPUTimingResult(Query);
		}

		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
		{
			return Inner->RHIBeginFrame(Args);
		}

		auto RHICreateViewport(const FRHIViewportCreateInfo& CreateInfo)
			-> TRefCountPtr<FRHIViewport> override
		{
			return Inner->RHICreateViewport(CreateInfo);
		}

		auto RHIResizeViewport(FRHIViewport* InViewport, uint32 InSizeX, uint32 InSizeY, bool bIsFullscreen) -> void override
		{
			return Inner->RHIResizeViewport(InViewport, InSizeX, InSizeY, bIsFullscreen);
		}

		auto RHICreateGraphicsPipelineState(FName DebugName, const FGraphicsPipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override
		{
			return Inner->RHICreateGraphicsPipelineState(DebugName, Initializer);
		}

		auto RHICreateComputePipelineState(FName DebugName, const FComputePipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIComputePipelineState> override
		{
			return Inner->RHICreateComputePipelineState(DebugName, Initializer);
		}

		auto RHISupportsParallelTranslate() const -> bool override
		{
			return Inner->RHISupportsParallelTranslate();
		}

		auto RHISupportsParallelRenderPasses() const -> bool override
		{
			return Inner->RHISupportsParallelRenderPasses();
		}

		auto RHICanTranslateShaderParameters(std::span<const FRHIShaderParameterResource> Parameters) const -> bool override
		{
			return Inner->RHICanTranslateShaderParameters(Parameters);
		}

		auto RHIGetViewportBackBuffer(FRHIViewport* InViewportRHI) -> TRefCountPtr<FRHITexture> override
		{
			return Inner->RHIGetViewportBackBuffer(InViewportRHI);
		}

		auto RHICreateVertexDeclaration(const FVertexDeclarationElementList& Elements) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override
		{
			return Inner->RHICreateVertexDeclaration(Elements);
		}

		auto RHIIsTextureSupported(const FRHITextureCreateDesc& CreateDesc) const -> bool override
		{
			return Inner->RHIIsTextureSupported(CreateDesc);
		}

		auto RHICreateTexture(FRHICommandListBase& RHICmdList, const FRHITextureCreateDesc& CreateDesc) noexcept -> FTextureRHIRef override
		{
			return Inner->RHICreateTexture(RHICmdList, CreateDesc);
		}

		auto RHISupportsTransientAliasing() const -> bool override
		{
			return Inner->RHISupportsTransientAliasing();
		}

		auto RHICreateAliasedTexture(const FRHITextureCreateDesc& Desc, FRHITexture* Source) noexcept -> FTextureRHIRef override
		{
			return Inner->RHICreateAliasedTexture(Desc, Source);
		}

		auto RHICreateAliasedBuffer(const FRHIBufferCreateDesc& Desc, FRHIBuffer* Source) noexcept -> FBufferRHIRef override
		{
			return Inner->RHICreateAliasedBuffer(Desc, Source);
		}

		auto RHICollectCompletedResources() -> void override
		{
			return Inner->RHICollectCompletedResources();
		}

		auto RHIUpdateTextureReference(
			FRHITextureReference* TextureReference,
			FRHITexture* NewTexture) -> void override
		{
			return Inner->RHIUpdateTextureReference(TextureReference, NewTexture);
		}

		auto RHICreateBlendState(const FBlendStateInitializerRHI& Initializer) -> FBlendStateRHIRef override
		{
			return Inner->RHICreateBlendState(Initializer);
		}

		auto RHICreateRasterizerState(const FRasterizerStateInitializerRHI& Initializer) -> FRasterizerStateRHIRef override
		{
			return Inner->RHICreateRasterizerState(Initializer);
		}

		auto RHICreateDepthStencilState(const FDepthStencilStateInitializerRHI& Initializer) -> FDepthStencilStateRHIRef override
		{
			return Inner->RHICreateDepthStencilState(Initializer);
		}

		auto RHICreateSampler(const FRHISamplerDesc& CreateDesc) noexcept -> TRefCountPtr<FRHISampler> override
		{
			return Inner->RHICreateSampler(CreateDesc);
		}

		auto RHICreateShader(const FRHIShaderCreateDesc& CreateDesc) noexcept -> TRefCountPtr<FRHIShader> override
		{
			return Inner->RHICreateShader(CreateDesc);
		}

		auto RHICreateBuffer(FRHICommandListImmediate& RHICmdList, const FRHIBufferCreateDesc& CreateDesc) noexcept -> FBufferRHIRef override
		{
			return Inner->RHICreateBuffer(RHICmdList, CreateDesc);
		}

		auto RHICreateBufferView(
			FRHIBuffer* Buffer,
			const FRHIBufferViewDesc& Desc
		) noexcept -> TRefCountPtr<FRHIBufferView> override
		{
			return Inner->RHICreateBufferView(Buffer, Desc);
		}

		auto RHICreateTextureView(
			FRHITexture* Texture,
			const FRHITextureViewDesc& Desc
		) noexcept -> TRefCountPtr<FRHITextureView> override
		{
			return Inner->RHICreateTextureView(Texture, Desc);
		}

		auto RHIReadTexture2D(
			FRHICommandListImmediate& RHICmdList,
			FRHITexture* Texture,
			uint32 MipIndex,
			uint32 ArraySlice,
			FByteBuffer& OutData
		) -> bool override
		{
			return Inner->RHIReadTexture2D(RHICmdList, Texture, MipIndex, ArraySlice, OutData);
		}

		auto RHIGetPipelineStateCache() -> FRHIPipelineStateCache* override
		{
			return Inner->RHIGetPipelineStateCache();
		}

		auto RHIGetPipelineCreationStatistics() const -> FRHIPipelineCreationStatistics override
		{
			return Inner->RHIGetPipelineCreationStatistics();
		}
	};
#endif

	auto RHIValidation::CreateDevice(std::unique_ptr<FDynamicRHI> Native) -> std::unique_ptr<FDynamicRHI>
	{
#if ENABLE_RHI_VALIDATION
		if (Native && IsEnabled()) return std::make_unique<FValidationRHI>(std::move(Native));
#endif
		return Native;
	}

	auto RHIValidation::FContextScope::Get(IRHICommandContext* Native) -> IRHICommandContext*
	{
#if ENABLE_RHI_VALIDATION
		if (Native && IsEnabled())
		{
			auto& Inner = Native->GetLowestLevelContext();
			auto& Outer = Inner.GetHighestLevelContext();
			if (&Inner != &Outer) return &Outer;
			return Contexts.emplace_back(std::make_unique<FValidationContext>(Inner, this)).get();
		}
#endif
		return Native;
	}
}
