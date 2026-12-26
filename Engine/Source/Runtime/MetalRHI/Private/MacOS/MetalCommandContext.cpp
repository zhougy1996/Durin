#include "Backend/RHIRenderPass.h"
#include "MetalDeviceProfile.h"
#include "Backend/RHICreation.h"
#include "Backend/RHITextureUpload.h"
#include "MetalCommandContext.h"
#include "MetalCommandEncoder.h"
#include "RHIThread.h"
#include "Backend/RHIValidation.h"
#include "RHIContext.h"
#include "Backend/RHICompletionBackend.h"
#include "MetalAutoreleasePool.h"
#include "MetalBuffer.h"
#include "MetalStateCache.h"
#include "MetalSubmission.h"
#include "MetalReadback.h"
#include <QuartzCore/QuartzCore.hpp>
#include "MetalTexture.h"
#include "MetalViewport.h"
#include "MetalResourceDescriptors.h"
#include "RHIShaderParameters.h"
#include "RHIResources.h"
#include "RHITransition.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	namespace
	{
		auto MetalLoad(ERHIRenderTargetLoadAction Action) -> MTL::LoadAction
		{
			switch (Action)
			{
			case ERHIRenderTargetLoadAction::Load: return MTL::LoadActionLoad;
			case ERHIRenderTargetLoadAction::Clear: return MTL::LoadActionClear;
			case ERHIRenderTargetLoadAction::DontCare: return MTL::LoadActionDontCare;
			}
			RHITerminateOnFailure("Metal render pass", "invalid load action");
		}

		auto MetalStore(ERHIRenderTargetStoreAction Action, bool Resolve = false) -> MTL::StoreAction
		{
			if (Resolve) return Action == ERHIRenderTargetStoreAction::Store
				? MTL::StoreActionStoreAndMultisampleResolve : MTL::StoreActionMultisampleResolve;
			return Action == ERHIRenderTargetStoreAction::Store ? MTL::StoreActionStore : MTL::StoreActionDontCare;
		}

		class FMetalCommandContextImpl final : public FMetalCommandContext
		{
		public:
			auto Configure(std::shared_ptr<FMetalSubmissionState> InState) -> void override
			{
				CheckRHIExecutionThread();
				Labels.Reset();
				State = std::move(InState);
				if (State) Labels.Configure(*State->Diagnostics);
			}
			auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
			{
				CheckRHIExecutionThread();
				StorageOwner = std::move(Owner);
				if (Active && StorageOwner)
					Active->Owners->StorageOwners.push_back(StorageOwner);
			}
			auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(Desc.Queue == FRHIQueueId{0},
					"Metal baseline accepts only graphics queue zero.");
				BeginRecording();
			}
			auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				require(Signal);
				SealRecording(Signal);
			}
			auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override
			{
				CheckRHIExecutionThread();
				requiref(State && !bFrameOpen && !Active,
					"Metal frame begin requires an idle command context.");
				bFrameOpen = true;
			}
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				CheckRHIExecutionThread();
				DURIN_PROFILE_CPU_ZONE_NAMED("Metal.FinalizePendingCommands");
				const FMetalAutoreleasePool Pool;
				requiref(State && !Active,
					"Metal submission requires closed logical GPU recordings.");
				return std::move(Pending);
			}
			auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *State; }
			auto RHIFinalizeForPresent(FRHIViewport*) -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{ return RHIFinalizePendingCommands(); }
			auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				requiref(bFrameOpen && !Active && !CurrentEncoder.IsActive(), "Metal frame end requires closed GPU submissions.");
				return RHIFinalizePendingCommands();
			}
			auto RHIEndFrame() -> void override
			{
				CheckRHIExecutionThread();

				bFrameOpen = false;
			}
			auto RHIBeginGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
			{
				CheckRHIExecutionThread();
				auto* Timing = dynamic_cast<FMetalGPUTimingQuery*>(Query);
				requiref(Timing && State && State->TimingPool && !CurrentEncoder.IsActive()
					&& Timing->Pool->Diagnostics == State->Diagnostics,
					"Metal timing requires a live device query outside a render pass.");
				OpenTimingQueries.push_back(std::make_shared<FMetalTimingInterval>(Timing));
				RecordTimingSample(*Timing, false);
			}
			auto RHIEndGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
			{
				CheckRHIExecutionThread();
				auto* Timing = dynamic_cast<FMetalGPUTimingQuery*>(Query);
				requiref(Timing && !OpenTimingQueries.empty() && OpenTimingQueries.back()->Query == Timing,
					"Metal timing intervals must end in nesting order.");
				require(Timing->CommitRecording());
				RecordTimingSample(*Timing, true);
				OpenTimingQueries.pop_back();
			}
			auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override { CheckRHIExecutionThread(); Labels.Push(Name); }
			auto RHIEndDiagnosticRegion() -> void override { CheckRHIExecutionThread(); Labels.Pop(); }
			auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName Name) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				bImplicitRenderSubmission = !Active;
				if (bImplicitRenderSubmission) BeginRecording();
				const auto Pass = ResolveRenderPassAttachments(Info);
				requiref(Pass, "Invalid Metal render pass: {}", Pass.error());
				bHasStencilPlane = false;
				auto Desc = NS::RetainPtr(MTL::RenderPassDescriptor::renderPassDescriptor());
				for (const auto& View : Pass->Views())
				{
					auto* Target = dynamic_cast<FMetalTexture*>(View.Texture);
					require(Target);
					auto* Texture = Target->GetHandle();
					const auto& Range = View.Range;
					if (View.Role == ERHIAttachmentRole::DepthStencil)
					{
						const auto& Layout = Info.RenderTargetLayout.DepthStencilAttachment;
						auto* Depth = Desc->depthAttachment();
						Depth->setTexture(Texture);
						Depth->setLevel(Range.FirstMip);
						Depth->setSlice(Range.FirstArrayLayer);
						Depth->setLoadAction(MetalLoad(Layout.LoadAction));
						Depth->setStoreAction(MetalStore(Layout.StoreAction));
						if (Layout.LoadAction == ERHIRenderTargetLoadAction::Clear)
							Depth->setClearDepth(Info.DepthStencilClearValue.ClearValue.DSValue.Depth);
						bHasStencilPlane = EnumHasAnyFlags(Range.Aspects, ERHITextureAspect::Stencil);
						// A packed PSO requires both native attachments. Preserve an unselected stencil plane.
						if (Layout.Format == EPixelFormat::D32S8)
						{
							auto* Stencil = Desc->stencilAttachment();
							Stencil->setTexture(Texture);
							Stencil->setLevel(Range.FirstMip);
							Stencil->setSlice(Range.FirstArrayLayer);
							Stencil->setLoadAction(bHasStencilPlane ? MetalLoad(Layout.StencilLoadAction) : MTL::LoadActionLoad);
							Stencil->setStoreAction(bHasStencilPlane ? MetalStore(Layout.StencilStoreAction) : MTL::StoreActionStore);
							if (Layout.StencilLoadAction == ERHIRenderTargetLoadAction::Clear)
								Stencil->setClearStencil(Info.DepthStencilClearValue.ClearValue.DSValue.Stencil);
						}
						continue;
					}
					auto* Attachment = Desc->colorAttachments()->object(View.Index);
					if (View.Role == ERHIAttachmentRole::Resolve)
					{
						Attachment->setResolveTexture(Texture);
						Attachment->setResolveLevel(Range.FirstMip);
						Attachment->setResolveSlice(Range.FirstArrayLayer);
						continue;
					}
					const auto& Color = Info.RenderTargetLayout.ColorAttachments[View.Index];
					Attachment->setTexture(Texture);
					Attachment->setLevel(Range.FirstMip);
					Attachment->setSlice(Range.FirstArrayLayer);
					Attachment->setLoadAction(MetalLoad(Color.RenderTarget.LoadAction));
					Attachment->setStoreAction(MetalStore(Color.RenderTarget.StoreAction, Color.bHasResolveTarget));
					if (Color.RenderTarget.LoadAction == ERHIRenderTargetLoadAction::Clear)
					{
						const auto& Clear = Info.ColorClearValues[View.Index].ClearValue.Color;
						Attachment->setClearColor(MTL::ClearColor::Make(Clear[0], Clear[1], Clear[2], Clear[3]));
					}
				}
				CurrentEncoder.BeginRender(*Active->Command.get(), *Desc.get(), Name);
				CurrentRenderTargetLayout = Info.RenderTargetLayout;
				RenderWidth = Pass->Extent.x;
				RenderHeight = Pass->Extent.y;
			}
			auto RHIEndRenderPass() -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(CurrentEncoder.GetRender(), "Metal render pass is not active.");
				CurrentEncoder.EndEncoding();
				StateCache.ResetGraphics();
				if (std::exchange(bImplicitRenderSubmission, false)) SealRecording();
			}
			auto RHIBeginDrawingViewport(FRHIViewport* Viewport,
				FRHITexture*) -> void override
			{
				CheckRHIExecutionThread();
				auto* MetalViewport = dynamic_cast<FMetalViewport*>(Viewport);
				requiref(State && MetalViewport && !Active && !CurrentEncoder.IsActive(),
					"Metal viewport drawing requires an idle context and viewport.");
				MetalViewport->ApplyRequestedPresentationPolicy();
			}
			auto RHIEndDrawingViewport(FRHIViewport* Viewport,
				bool bPresent, bool) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				auto* MetalViewport = dynamic_cast<FMetalViewport*>(Viewport);
				requiref(State && MetalViewport && !Active && !CurrentEncoder.IsActive(),
					"Metal viewport presentation requires a closed GPU submission.");
				if (!bPresent) return;
				auto BackBuffer = MetalViewport->SnapshotBackBuffer();
				if (!BackBuffer) return;
				auto* Layer = MetalViewport->GetLayer();
				MetalViewport->ApplyRequestedPresentationPolicy();
				auto Drawable = [&]() {
					DURIN_PROFILE_CPU_ZONE_NAMED("Metal.Present.AcquireDrawable");
					return NS::RetainPtr(Layer->nextDrawable());
				}();
				if (!Drawable) return;
				auto* Source = static_cast<FMetalTexture*>(BackBuffer.GetReference())->GetHandle();
				auto* Destination = Drawable->texture();
				if (Source->width() != Destination->width()
					|| Source->height() != Destination->height()
					|| Source->pixelFormat() != Destination->pixelFormat()) return;
				auto Command = State->CreateCommandBuffer();
				auto* Encoder = CurrentEncoder.BeginBlit(*Command.get(), "Present");
				Encoder->copyFromTexture(Source, 0, 0, MTL::Origin::Make(0, 0, 0),
					MTL::Size::Make(Source->width(), Source->height(), 1), Destination, 0, 0,
					MTL::Origin::Make(0, 0, 0));
				CurrentEncoder.EndEncoding();
				Command->presentDrawable(Drawable.get());
				auto Owners = std::make_shared<FMetalSubmissionOwners>();
				Owners->Drawable = std::move(Drawable);
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Metal.Present.Commit");
					CommitStandalone(Command, Owners);
				}
				MetalViewport->TrackPresent(Command);
				MetalViewport->RecordSuccessfulPresentation();
				if (Profiling::RecordEditorShellFirstPresent())
					DURIN_PROFILE_STARTUP_FIRST_PRESENT();
			}
			auto RHISetViewport(float MinX, float MinY, float MinZ,
				float MaxX, float MaxY, float MaxZ) -> void override
			{
				CheckRHIExecutionThread();
				auto* Render = CurrentEncoder.GetRender();
				const FMetalAutoreleasePool Pool;
				requiref(Render && std::isfinite(MinX)
					&& std::isfinite(MinY) && std::isfinite(MinZ)
					&& std::isfinite(MaxX) && std::isfinite(MaxY)
					&& std::isfinite(MaxZ)
					&& MinX >= 0 && MinY >= 0 && MaxX > MinX && MaxY > MinY
					&& MaxX <= RenderWidth && MaxY <= RenderHeight
					&& MinZ >= 0 && MinZ <= 1 && MaxZ >= MinZ && MaxZ <= 1,
					"Invalid Metal viewport bounds.");
				Render->setViewport(MTL::Viewport{
					MinX, MinY, MaxX - MinX, MaxY - MinY, MinZ, MaxZ});
				RHISetScissor(MinX, MinY, MaxX - MinX, MaxY - MinY);
			}
			auto RHISetScissor(float MinX, float MinY,
				float Width, float Height) -> void override
			{
				CheckRHIExecutionThread();
				auto* Render = CurrentEncoder.GetRender();
				const FMetalAutoreleasePool Pool;
				requiref(Render && std::isfinite(MinX)
					&& std::isfinite(MinY) && std::isfinite(Width)
					&& std::isfinite(Height) && MinX >= 0 && MinY >= 0
					&& Width > 0 && Height > 0
					&& MinX + Width <= RenderWidth
					&& MinY + Height <= RenderHeight,
					"Invalid Metal scissor bounds.");
				Render->setScissorRect(MTL::ScissorRect{
					static_cast<NS::UInteger>(MinX),
					static_cast<NS::UInteger>(MinY),
					static_cast<NS::UInteger>(Width),
					static_cast<NS::UInteger>(Height)});
			}
			auto RHISetDepthBias(float ConstantFactor, float Clamp,
				float SlopeFactor) -> void override
			{
				CheckRHIExecutionThread();
				auto* Render = CurrentEncoder.GetRender();
				const FMetalAutoreleasePool Pool;
				requiref(Render && StateCache.AllowsDepthBias()
					&& std::isfinite(ConstantFactor) && std::isfinite(Clamp)
					&& std::isfinite(SlopeFactor),
					"Metal depth bias requires an active depth-bias pipeline and finite values.");
				Render->setDepthBias(ConstantFactor, SlopeFactor, Clamp);
			}
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& State) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				StateCache.SetGraphicsPipeline(State, CurrentRenderTargetLayout, bHasStencilPlane);
			}
			auto RHISetComputePipelineState(FRHIComputePipelineState& State) -> void override
			{
				CheckRHIExecutionThread();
				requiref(Active && !CurrentEncoder.IsActive(), "Metal compute requires a submission outside a render pass.");
				StateCache.SetComputePipeline(State);
			}
			auto RHIBindVertexBuffer(uint32 Stream, FRHIBuffer* Resource, uint32 Offset) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				StateCache.SetVertexBuffer(Stream, Resource, Offset);
			}
			auto RHIBindIndexBuffer(FRHIBuffer* Resource, uint32 Offset) -> void override
			{
				CheckRHIExecutionThread();
				StateCache.SetIndexBuffer(Resource, Offset);
			}
			void RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) override
			{
				CheckRHIExecutionThread();
				require(Active && !CurrentEncoder.IsActive() && Barrier.Before != Barrier.After);
				// Every encoder ends before handoff. The single direct queue tracks
				// dependencies across all resources on this hazard-tracked heap.
				const FMetalPlacement* Prior = nullptr;
				for (auto* Resource : {Barrier.Before, Barrier.After})
				{
					if (!Resource) continue;
					const FMetalPlacement* Owner = nullptr;
					if (auto* Texture = dynamic_cast<FMetalTexture*>(Resource)) Owner = Texture->GetPlacement().get();
					if (auto* Buffer = dynamic_cast<FMetalBuffer*>(Resource)) Owner = Buffer->GetPlacement().get();
					requiref(Owner && (!Prior || Prior == Owner), "Metal handoff requires one shared placement.");
					Prior = Owner;
					PublishTrackedAccess({static_cast<FRHIViewableResource*>(Resource), ERHIAccess::None, ERHIPipeline::None});
				}
			}

			void RHITransition(std::span<const FRHITransitionInfo> Infos) override
			{
				CheckRHIExecutionThread();
				for (const auto& Info : Infos)
				{
					if (Info.Buffer)
						requiref(dynamic_cast<FMetalBuffer*>(Info.Buffer), "Metal transition requires a native buffer.");
					else
						requiref(dynamic_cast<FMetalTexture*>(Info.Texture), "Metal transition requires a native texture.");
				}
			}
			auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferCopyRegion> Regions) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(Active && ValidateBufferCopies(Source, Destination, Regions),
					"Invalid Metal buffer copy recording.");
				auto* SourceBuffer = static_cast<FMetalBuffer*>(Source);
				auto* DestinationBuffer = static_cast<FMetalBuffer*>(Destination);
				auto* Encoder = CurrentEncoder.BeginBlit(*Active->Command.get(), "CopyBuffer");
				for (const auto& Region : Regions)
					Encoder->copyFromBuffer(
						SourceBuffer->GetHandle(),
						Region.SourceOffset,
						DestinationBuffer->GetHandle(),
						Region.DestinationOffset,
						Region.Size);
				CurrentEncoder.EndEncoding();
			}
			auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(Active && ValidateBufferToTextureCopies(Source, Destination, Regions),
					"Invalid Metal buffer-to-texture copy.");
				auto* Buffer = static_cast<FMetalBuffer*>(Source);
				auto* Texture = static_cast<FMetalTexture*>(Destination);
				auto* Encoder = CurrentEncoder.BeginBlit(*Active->Command.get(), "CopyBufferToTexture");
				for (const auto& Region : Regions)
				{
					const bool bVolume = Destination->GetDimension() == ETextureDimension::Texture3D;
					const auto Layout = GetBufferTextureCopyFootprint(*Texture, Region);
					require(Layout);
					const auto [RowPitch, ImagePitch, Size] = *Layout;
					for (uint32 Layer = 0; Layer < Region.TextureNumArrayLayers; ++Layer)
						Encoder->copyFromBuffer(Buffer->GetHandle(), Region.BufferOffset + Layer * ImagePitch, RowPitch, ImagePitch, MTL::Size::Make(Region.TextureExtent.Width,
								Region.TextureExtent.Height,
								bVolume ? Region.TextureExtent.Depth : 1), Texture->GetHandle(), bVolume ? 0 : Region.TextureFirstArrayLayer + Layer, Region.TextureMip, MTL::Origin::Make(
								Region.TextureOffset.X, Region.TextureOffset.Y,
								bVolume ? Region.TextureOffset.Z : 0));
				}
				CurrentEncoder.EndEncoding();
			}
			auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(Active && ValidateTextureToBufferCopies(Source, Destination, Regions),
					"Invalid Metal texture-to-buffer copy.");
				auto* Texture = static_cast<FMetalTexture*>(Source);
				auto* Buffer = static_cast<FMetalBuffer*>(Destination);
				auto* Encoder = CurrentEncoder.BeginBlit(*Active->Command.get(), "CopyTextureToBuffer");
				for (const auto& Region : Regions)
				{
					const bool bVolume = Source->GetDimension() == ETextureDimension::Texture3D;
					const auto Layout = GetBufferTextureCopyFootprint(*Texture, Region);
					require(Layout);
					const auto [RowPitch, ImagePitch, Size] = *Layout;
					for (uint32 Layer = 0; Layer < Region.TextureNumArrayLayers; ++Layer)
						Encoder->copyFromTexture(Texture->GetHandle(), bVolume ? 0 : Region.TextureFirstArrayLayer + Layer, Region.TextureMip, MTL::Origin::Make(Region.TextureOffset.X,
								Region.TextureOffset.Y, bVolume ? Region.TextureOffset.Z : 0), MTL::Size::Make(Region.TextureExtent.Width,
								Region.TextureExtent.Height,
								bVolume ? Region.TextureExtent.Depth : 1), Buffer->GetHandle(), Region.BufferOffset + Layer * ImagePitch, RowPitch, ImagePitch);
				}
				CurrentEncoder.EndEncoding();
			}
			auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination,
			std::span<const FRHITextureCopyRegion> Regions) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(Active && ValidateTextureCopies(Source, Destination, Regions),
					"Invalid Metal texture copy.");
				requiref((Source->GetDimension() == ETextureDimension::Texture3D)
					== (Destination->GetDimension() == ETextureDimension::Texture3D),
					"Metal texture copy cannot mix volume and layered textures.");
				auto* SourceTexture = static_cast<FMetalTexture*>(Source);
				auto* DestinationTexture = static_cast<FMetalTexture*>(Destination);
				auto* Encoder = CurrentEncoder.BeginBlit(*Active->Command.get(), "CopyTexture");
				for (const auto& Region : Regions)
				{
					const bool bVolume = Source->GetDimension() == ETextureDimension::Texture3D;
					for (uint32 Layer = 0; Layer < Region.NumArrayLayers; ++Layer)
						Encoder->copyFromTexture(SourceTexture->GetHandle(), bVolume ? 0 : Region.SourceFirstArrayLayer + Layer, Region.SourceMip, MTL::Origin::Make(Region.SourceOffset.X, Region.SourceOffset.Y,
								bVolume ? Region.SourceOffset.Z : 0), MTL::Size::Make(Region.Extent.Width, Region.Extent.Height,
								bVolume ? Region.Extent.Depth : 1), DestinationTexture->GetHandle(), bVolume ? 0 : Region.DestinationFirstArrayLayer + Layer, Region.DestinationMip, MTL::Origin::Make(Region.DestinationOffset.X,
								Region.DestinationOffset.Y,
								bVolume ? Region.DestinationOffset.Z : 0));
				}
				CurrentEncoder.EndEncoding();
			}
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset,
			const FRHIBufferUploadData& Data) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(State && !CurrentEncoder.IsActive() && Buffer
					&& Offset <= Buffer->GetSize()
					&& Data.GetSize() <= Buffer->GetSize() - Offset,
					"Metal buffer upload exceeds its target range.");
				const bool bImplicitUpload = !Active;
				if (bImplicitUpload) BeginRecording();
				auto StagingOwner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferUpload, Data.GetSize());
				auto* Staging = StagingOwner.get();
				if (!Staging) RHITerminateOnFailure("Metal native allocation", "Metal buffer upload staging allocation failed.");
				Data.CopyTo(Staging->contents());
				auto* Target = static_cast<FMetalBuffer*>(Buffer);
				auto* Encoder = CurrentEncoder.BeginBlit(*Active->Command.get(), "UploadBuffer");
				Encoder->copyFromBuffer(Staging, 0, Target->GetHandle(), Offset, Data.GetSize());
				CurrentEncoder.EndEncoding();
				State->Diagnostics->RecordTransfer(true, Data.GetSize());
				RecordValidationAccess({Target}, ERHIAccess::TransferWrite);
				if (bImplicitUpload) SealRecording();
			}
			auto RHIInitializeTexture(FRHITexture* Texture) -> void override
			{
				CheckRHIExecutionThread();
				requiref(Texture && (Texture->GetDimension() == ETextureDimension::Texture2D
					|| Texture->GetDimension() == ETextureDimension::Texture2DArray
					|| Texture->GetDimension() == ETextureDimension::TextureCube
					|| Texture->GetDimension() == ETextureDimension::TextureCubeArray
					|| Texture->GetDimension() == ETextureDimension::Texture3D)
					&& ToMetalPixelFormat(Texture->GetFormat()) != MTL::PixelFormatInvalid,
					"Metal texture initialization requires a supported texture.");
				// Private Metal textures require no explicit creation-layout transition.
			}
			auto RHIUpdateTexture(FRHITexture& Texture, const FRHITextureUploadData& Upload) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				require(State && ToMetalPixelFormat(Texture.GetFormat()) != MTL::PixelFormatInvalid);
				require(!Upload.IsVolume() || EnumHasAnyFlags(Texture.GetFlags(), ETextureCreateFlags::DestinationCopy));
				const auto& Region = Upload.GetRegion();
				const auto& Layout = Upload.GetLayout();
				const NS::UInteger ByteCount = Layout.Size;
				auto StagingOwner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferUpload, ByteCount);
				auto* Staging = StagingOwner.get();
				if (!Staging) RHITerminateOnFailure("Metal native allocation", "Metal texture upload staging allocation failed.");
				std::memcpy(Staging->contents(), Upload.GetData().data(), ByteCount);
				if (!Active) RHISubmitCommands();
				auto Command = Active ? Active->Command : State->CreateCommandBuffer();
				auto* Encoder = CurrentEncoder.BeginBlit(*Command.get(), "UploadTexture");
				auto* Native = static_cast<FMetalTexture&>(Texture).GetHandle();
				Encoder->copyFromBuffer(
					Staging,
					0,
					Layout.RowPitch,
					Layout.DepthPitch,
					MTL::Size::Make(Region.Width, Region.Height, Region.Depth),
					Native,
					Upload.GetLayer(),
					Upload.GetMip(),
					MTL::Origin::Make(Region.DestX, Region.DestY, Region.DestZ));
				CurrentEncoder.EndEncoding();
				State->Diagnostics->RecordTransfer(true, ByteCount);
				if (!Active) CommitStandalone(Command, std::make_shared<FMetalSubmissionOwners>());
			}
			auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex,
				uint32 ArraySlice, FByteBuffer& OutData) -> bool override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				OutData.clear();
				if (!State || Active) return false;
				auto Copy = FMetalTextureReadback::Prepare(*State->SharedBuffers, Texture, MipIndex, ArraySlice);
				if (!Copy) return false;
				RHISubmitCommands();
				auto Command = State->CreateCommandBuffer();
				if (!EncodeTextureReadback(Command, *Copy)) return false;
				CommitStandalone(Command, State->Diagnostics->bEnabled ? std::make_shared<FMetalSubmissionOwners>() : nullptr);
				{
					const FMetalDiagnostics::FWait Wait(*State->Diagnostics);
					Command->waitUntilCompleted();
				}
				return Command->status() == MTL::CommandBufferStatusCompleted && Copy->Staging.CopyTo(OutData);
			}
			auto RHIEnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				if (!Request) return;
				if (Request->GetState() != ERHIGPUReadbackState::Pending) { Request->Abandon(); return; }
				if (!State || !Active || !Source || !NumBytes
					|| Offset > Source->GetSize() || NumBytes > Source->GetSize() - Offset) { Request->Fail(); return; }
				auto Lease = State->ReadbackPool->TryAcquire(NumBytes);
				if (!Lease) { Request->Fail(); return; }
				auto* Encoder = CurrentEncoder.BeginBlit(*Active->Command.get(), "ReadBuffer");
				auto* Native = static_cast<FMetalBuffer*>(Source)->GetHandle();
				Encoder->copyFromBuffer(Native, Offset, Lease->GetHandle(), 0, NumBytes);
				CurrentEncoder.EndEncoding();
				State->Diagnostics->RecordTransfer(false, NumBytes);
				Active->Owners->Readbacks.push_back({std::move(*Lease), std::move(Request)});
			}
			auto RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void override
			{
				CheckRHIExecutionThread();
				if (!State || Active) return;
				RHISubmitCommands();
				std::unique_lock Lock(State->Mutex);
				if (Request.GetState() != ERHIGPUReadbackState::Pending) return;
				const FMetalDiagnostics::FWait Wait(*State->Diagnostics);
				State->Completion.wait(Lock, [&] { return Request.GetState() != ERHIGPUReadbackState::Pending; });
			}

			auto RHIEnqueueTextureReadback(FRHITexture* Texture, uint32 MipIndex,
				uint32 ArraySlice, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				if (!Request) return;
				if (Request->GetState() != ERHITextureReadbackState::Pending) { Request->Abandon(); return; }
				if (!State) { Request->Fail(); return; }
				auto Copy = FMetalTextureReadback::Prepare(*State->SharedBuffers, Texture, MipIndex, ArraySlice);
				if (!Copy) { Request->Fail(); return; }
				if (!Active) RHISubmitCommands();
				auto Command = Active ? Active->Command : State->CreateCommandBuffer();
				if (!EncodeTextureReadback(Command, *Copy))
					RHITerminateOnFailure("Metal readback", "command or encoder allocation failed");

				auto Owners = Active ? Active->Owners : std::make_shared<FMetalSubmissionOwners>();
				Owners->Readbacks.push_back({std::move(Copy->Staging), std::move(Request)});
				if (!Active) CommitStandalone(Command, Owners);
			}

			auto RHIBlockUntilGPUIdle() -> void override
			{
				CheckRHIExecutionThread();
				RHISubmitCommands();
				std::unique_lock Lock(State->Mutex);
				if (!State->PendingCallbacks) return;
				const FMetalDiagnostics::FWait Wait(*State->Diagnostics);
				State->Completion.wait(Lock,
					[this] { return State->PendingCallbacks == 0; });
			}
			auto RHISetShaderParameters(FRHIShader* Shader,
				const std::span<const FRHIShaderParameterResource>& Parameters) -> void override
			{
				CheckRHIExecutionThread();
				requiref(Active && Shader && StateCache.TrySetShaderParameters(*Shader, Parameters, *Active->Owners),
					"Invalid Metal shader parameter update.");
			}

			auto BeginDispatch() -> std::pair<MTL::ComputeCommandEncoder*, MTL::Size>
			{
				CheckRHIExecutionThread();
				require(Active && !CurrentEncoder.IsActive());
				auto* Encoder = CurrentEncoder.BeginCompute(*Active->Command.get());
				return {Encoder, StateCache.CommitCompute()};
			}
			auto RHIDispatch(uint32 X, uint32 Y, uint32 Z) -> void override
			{
				const FMetalAutoreleasePool Pool;
				require(X && Y && Z);
				const auto [Encoder, Group] = BeginDispatch();
				Encoder->dispatchThreadgroups(MTL::Size::Make(X, Y, Z), Group);
				CurrentEncoder.EndEncoding();
			}
			auto RHIDispatchIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void override
			{
				const FMetalAutoreleasePool Pool;
				auto* Arguments = GetIndirectArguments<FRHIDispatchIndirectArguments>(ArgumentBuffer, Offset);
				const auto [Encoder, Group] = BeginDispatch();
				Encoder->dispatchThreadgroups(Arguments, Offset, Group);
				CurrentEncoder.EndEncoding();
			}
			auto RHIDraw(const FRHIDrawArguments& Args) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				require(Args.VertexCount && Args.InstanceCount);
				const auto Primitive = StateCache.CommitGraphics();
				CurrentEncoder.GetRender()->drawPrimitives(Primitive, Args.FirstVertex, Args.VertexCount,
					Args.InstanceCount, Args.FirstInstance);
			}
			auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Args) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				require(Args.IndexCount && Args.InstanceCount);
				const auto Index = StateCache.GetIndexBinding(Args.FirstIndex, Args.IndexCount);
				const auto Primitive = StateCache.CommitGraphics();
				CurrentEncoder.GetRender()->drawIndexedPrimitives(Primitive, Args.IndexCount, Index.Type,
					Index.Buffer, Index.Offset, Args.InstanceCount, Args.VertexOffset, Args.FirstInstance);
			}
			auto RHIDrawIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				auto* Arguments = GetIndirectArguments<FRHIDrawIndirectArguments>(ArgumentBuffer, Offset);
				const auto Primitive = StateCache.CommitGraphics();
				CurrentEncoder.GetRender()->drawPrimitives(Primitive, Arguments, Offset);
			}
			auto RHIDrawIndexedIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				auto* Arguments = GetIndirectArguments<FRHIDrawIndexedIndirectArguments>(ArgumentBuffer, Offset);
				const auto Index = StateCache.GetIndexBinding();
				const auto Primitive = StateCache.CommitGraphics();
				CurrentEncoder.GetRender()->drawIndexedPrimitives(Primitive, Index.Type, Index.Buffer, Index.Offset, Arguments, Offset);
			}
		private:
			template<typename T>
			static auto GetIndirectArguments(FRHIBuffer* Resource, uint64 Offset) -> MTL::Buffer*
			{
				auto* Buffer = dynamic_cast<FMetalBuffer*>(Resource);
				requiref(Buffer && EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::DrawIndirect)
					&& Offset <= Buffer->GetSize() && sizeof(T) <= Buffer->GetSize() - Offset,
					"Metal indirect arguments exceed the argument buffer.");
				return Buffer->GetHandle();
			}

			auto EncodeTextureReadback(const NS::SharedPtr<MTL::CommandBuffer>& Command, const FMetalTextureReadback& Copy) -> bool
			{
				auto* Encoder = CurrentEncoder.TryBeginBlit(*Command.get(), "ReadTexture");
				if (!Encoder) return false;
				Copy.Encode(*Encoder);
				CurrentEncoder.EndEncoding();
				State->Diagnostics->RecordTransfer(false, Copy.Staging.GetSize());
				return true;
			}

			void CommitStandalone(const NS::SharedPtr<MTL::CommandBuffer>& Command,
				const std::shared_ptr<FMetalSubmissionOwners>& Owners)
			{
				FlushValidationForSubmit();
				CommitStandaloneMetalCommand(State, *Command.get(), Owners);
			}

			void BeginRecording()
			{
				requiref(State && !Active, "Metal GPU submissions cannot nest.");
				Active.emplace(*State);
				if (StorageOwner) Active->Owners->StorageOwners.push_back(StorageOwner);
			}

			void SealRecording(const FRHIGPUSyncPointRef& Signal = FRHIGPUSyncPoint::Create())
			{
				requiref(Active && !CurrentEncoder.IsActive(), "Metal submission requires a closed encoder.");
				for (const auto& Interval : OpenTimingQueries)
				{
					// A marker inside this buffer already defines a partial boundary.
					if (std::ranges::any_of(Active->Owners->TimingSamples, [&](const auto& Sample) {
						return Sample.Interval == Interval;
					})) continue;
					Interval->AddSubmission();
					Active->Owners->TimingSamples.push_back({Interval, true});
				}
				StateCache.ResetCompute();
				if (!Pending) Pending = std::make_unique<FMetalPlatformCommandBatch>(State);
				Pending->Append(std::move(*Active), Signal);
				Active.reset();
			}

			auto RecordTimingSample(FMetalGPUTimingQuery& Query, bool bEnd) -> void
			{
				const FMetalAutoreleasePool Pool;
				requiref(State && !CurrentEncoder.IsActive(), "Metal timing samples require a closed encoder.");
				const bool bStandalone = !Active;
				if (bStandalone) BeginRecording();
				CurrentEncoder.EncodeTimestamp(*Active->Command.get(), Query, bEnd);
				if (!bEnd) OpenTimingQueries.back()->AddSubmission();
				Active->Owners->TimingSamples.push_back({OpenTimingQueries.back(), bStandalone});
				if (bStandalone) SealRecording();
			}
		public:
			auto CancelPending() -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				if (!State) return;
				Pending.reset();
				if (Active) Active->Owners->Abandon();
				for (const auto& Interval : OpenTimingQueries) Interval->Complete(false);
				OpenTimingQueries.clear();
				if (CurrentEncoder.IsActive()) CurrentEncoder.EndEncoding();
				StateCache.ResetGraphics();
				StateCache.ResetCompute();
				Active.reset();
				bImplicitRenderSubmission = false;
				StorageOwner.reset();
				bFrameOpen = false;
			}
		private:
			std::shared_ptr<FMetalSubmissionState> State;
			std::shared_ptr<void> StorageOwner;
			std::optional<FMetalPendingSubmission> Active;
			bool bImplicitRenderSubmission = false;
			FMetalEncoderLabels Labels;
			FMetalCommandEncoder CurrentEncoder{Labels};
			bool bFrameOpen = false;
			FRHIRenderTargetLayout CurrentRenderTargetLayout;
			bool bHasStencilPlane = false;
			uint32 RenderWidth = 0;
			uint32 RenderHeight = 0;
			FMetalStateCache StateCache{CurrentEncoder};
			std::unique_ptr<FMetalPlatformCommandBatch> Pending;
			std::vector<std::shared_ptr<FMetalTimingInterval>> OpenTimingQueries;
		};

	}

	auto CreateMetalCommandContext() -> std::unique_ptr<FMetalCommandContext>
	{ return std::make_unique<FMetalCommandContextImpl>(); }
}
