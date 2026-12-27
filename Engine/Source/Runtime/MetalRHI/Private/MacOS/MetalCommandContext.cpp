#include "Backend/RHIRenderPass.h"
#include "MetalDeviceProfile.h"
#include "MetalShaderFormat.h"
#include "Backend/RHIShaderBufferBinding.h"
#include "Backend/RHICreation.h"
#include "Backend/RHITextureUpload.h"
#include "MetalCommandContext.h"
#include "RHIThread.h"
#include "Backend/RHIValidation.h"
#include "RHIContext.h"
#include "Backend/RHICompletionBackend.h"
#include "MetalAutoreleasePool.h"
#include "MetalBuffer.h"
#include "MetalPipeline.h"
#include "MetalSubmission.h"
#include <QuartzCore/QuartzCore.hpp>
#include "MetalSampler.h"
#include "MetalTexture.h"
#include "MetalViewport.h"
#include "MetalResourceDescriptors.h"
#include "RHIShaderParameters.h"
#include "RHIResources.h"
#include "RHITransition.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	static auto GetShaderTexture(const FRHIShaderParameterResource& Parameter) -> MTL::Texture*
	{
		if (auto* Texture = dynamic_cast<FMetalTexture*>(Parameter.Resource); Texture && Parameter.Type == ERHIBindingType::Texture)
			return Texture->GetHandle();
		if (IsShaderView(Parameter.Resource->GetResourceType()))
		{
			require(MatchesShaderView(Parameter.Resource, Parameter.Type));
			return Parameter.Resource->GetResourceType() == ERHIResourceType::ShaderResourceView
				? static_cast<TMetalShaderView<FRHIShaderResourceView>*>(Parameter.Resource)->GetHandle()
				: static_cast<TMetalShaderView<FRHIUnorderedAccessView>*>(Parameter.Resource)->GetHandle();
		}
		RHITerminateOnFailure("Metal texture binding", "expected a typed shader view");
	}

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

		using FBoundBufferAllocations = std::vector<std::shared_ptr<FMetalUniformAllocation>>;

		auto CancelSubmissions(FMetalSubmissionState& State, std::span<const FMetalPendingSubmission> Submissions) -> void
		{
			std::lock_guard Lock(State.Mutex);
			for (const auto& Submission : Submissions)
			{
				if (Submission.Producer.GetState() != ERHIGPUSubmissionState::Pending) continue;
				for (const auto& Readback : Submission.Readbacks) Readback.Request->Abandon();
				for (const auto& Sample : Submission.TimingSamples) Sample.Interval->Complete(false);
				State.Timeline->Cancel(Submission.Producer);
			}
		}

		struct FMetalPlatformCommandBatch final : IRHIPlatformCommandBatch
		{
			FMetalPlatformCommandBatch(std::shared_ptr<FMetalSubmissionState> InState,
				std::vector<FMetalPendingSubmission>&& InSubmissions)
				: State(std::move(InState)), Submissions(std::move(InSubmissions)) {}

			~FMetalPlatformCommandBatch() override
			{
				if (!Submissions.empty()) CancelSubmissions(*State, Submissions);
			}
			std::shared_ptr<FMetalSubmissionState> State;
			std::vector<FMetalPendingSubmission> Submissions;
		};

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
					Active->StorageOwners.push_back(StorageOwner);
			}
			auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(State && !Active, "Metal GPU submissions cannot nest.");
				requiref(Desc.Queue == FRHIQueueId{0},
					"Metal baseline accepts only graphics queue zero.");
				FMetalPendingSubmission Submission;
				Submission.Command = NS::RetainPtr(State->Queue->commandBuffer());
				requiref(static_cast<bool>(Submission.Command),
					"Metal command queue could not allocate a command buffer.");
				if (StorageOwner) Submission.StorageOwners.push_back(StorageOwner);
				Active.emplace(std::move(Submission));
				ComputePipeline = nullptr;
				ComputeParameters.Reset();
				ComputeBufferAllocations.clear();
				GraphicsPipeline = nullptr;
				BoundVertexStreams = 0;
				IndexBuffer = nullptr;
				GraphicsParameters.Reset();
				GraphicsBufferAllocations.clear();
			}
			auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void override
			{
				CheckRHIExecutionThread();
				requiref(State && Active && Signal && !RenderEncoder,
					"Metal GPU submission end requires an active recording and signal.");
				{
					std::lock_guard Lock(State->Mutex);
					requiref(State->Timeline->RegisterSyncPoint(Signal),
						"Metal GPU signal must be live and unassigned.");
					Active->Producer = Signal;
				}
				QueueActiveSubmission();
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
				if (Pending.empty()) return {};
				return std::make_unique<FMetalPlatformCommandBatch>(State, std::move(Pending));
			}
			auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *State; }
			auto RHIFinalizeForPresent(FRHIViewport*) -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{ return RHIFinalizePendingCommands(); }
			auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				requiref(bFrameOpen && !Active && !RenderEncoder, "Metal frame end requires closed GPU submissions.");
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
				requiref(Timing && State && State->TimingPool && !RenderEncoder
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
				if (!Active && State)
				{
					FMetalPendingSubmission Submission;
					Submission.Command = NS::RetainPtr(State->Queue->commandBuffer());
					requiref(static_cast<bool>(Submission.Command),
						"Metal implicit render command allocation failed.");
					if (StorageOwner) Submission.StorageOwners.push_back(StorageOwner);
					Active.emplace(std::move(Submission));
					bImplicitRenderSubmission = true;
				}
				require(Active && !RenderEncoder);
				const auto Pass = ResolveRenderPassAttachments(Info);
				requiref(Pass, "Invalid Metal render pass: {}", Pass.error());
				bHasStencilPlane = false;
				auto Desc = NS::RetainPtr(MTL::RenderPassDescriptor::renderPassDescriptor());
				for (const auto& View : Pass->Views())
				{
					auto* Target = dynamic_cast<FMetalTexture*>(View.Texture);
					require(Target);
					auto* Texture = Target->GetHandle();
					Active->NativeResources.push_back(NS::RetainPtr(Texture));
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
				RenderEncoder = NS::RetainPtr(Active->Command->renderCommandEncoder(Desc.get()));
				requiref(static_cast<bool>(RenderEncoder), "Metal render encoder creation failed.");
				Labels.Begin(*Active->Command.get(), *RenderEncoder.get(), "Render", Name);
				CurrentRenderTargetLayout = Info.RenderTargetLayout;
				RenderWidth = Pass->Extent.x;
				RenderHeight = Pass->Extent.y;
			}
			auto RHIEndRenderPass() -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(static_cast<bool>(RenderEncoder), "Metal render pass is not active.");
				Labels.End(*RenderEncoder.get());
				RenderEncoder.reset();
				GraphicsPipeline = nullptr;
				BoundVertexStreams = 0;
				IndexBuffer = nullptr;
				GraphicsParameters.Reset();
				GraphicsBufferAllocations.clear();
				if (bImplicitRenderSubmission)
				{
					std::lock_guard Lock(State->Mutex);
					Active->Producer = State->Timeline->CreateSyncPoint();
					requiref(Active->Producer,
						"Metal implicit render submission could not reserve its queue.");
					QueueActiveSubmission();
					bImplicitRenderSubmission = false;
				}
			}
			auto RHIBeginDrawingViewport(FRHIViewport* Viewport,
				FRHITexture*) -> void override
			{
				CheckRHIExecutionThread();
				auto* MetalViewport = dynamic_cast<FMetalViewport*>(Viewport);
				requiref(State && MetalViewport && !Active && !RenderEncoder,
					"Metal viewport drawing requires an idle context and viewport.");
				MetalViewport->ApplyRequestedPresentationPolicy();
			}
			auto RHIEndDrawingViewport(FRHIViewport* Viewport,
				bool bPresent, bool) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				auto* MetalViewport = dynamic_cast<FMetalViewport*>(Viewport);
				requiref(State && MetalViewport && !Active && !RenderEncoder,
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
				auto Command = NS::RetainPtr(State->Queue->commandBuffer());
				requiref(static_cast<bool>(Command), "Metal presentation command allocation failed.");
				auto Encoder = BeginBlit(Command, "Present");
				requiref(static_cast<bool>(Encoder), "Metal presentation blit encoder failed.");
				Encoder->copyFromTexture(Source, 0, 0, MTL::Origin::Make(0, 0, 0),
					MTL::Size::Make(Source->width(), Source->height(), 1), Destination, 0, 0,
					MTL::Origin::Make(0, 0, 0));
				Labels.End(*Encoder.get());
				Command->presentDrawable(Drawable.get());
				auto Owners = std::make_shared<FMetalSubmissionOwners>();
				Owners->NativeResources.push_back(NS::RetainPtr(Source));
				Owners->NativeResources.push_back(NS::RetainPtr(Destination));
				Owners->Drawable = std::move(Drawable);
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Metal.Present.Commit");
					CommitStandalone(Command, Owners);
				}
				MetalViewport->RecordSuccessfulPresentation();
				if (Profiling::RecordEditorShellFirstPresent())
					DURIN_PROFILE_STARTUP_FIRST_PRESENT();
			}
			auto RHISetViewport(float MinX, float MinY, float MinZ,
				float MaxX, float MaxY, float MaxZ) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && std::isfinite(MinX)
					&& std::isfinite(MinY) && std::isfinite(MinZ)
					&& std::isfinite(MaxX) && std::isfinite(MaxY)
					&& std::isfinite(MaxZ)
					&& MinX >= 0 && MinY >= 0 && MaxX > MinX && MaxY > MinY
					&& MaxX <= RenderWidth && MaxY <= RenderHeight
					&& MinZ >= 0 && MinZ <= 1 && MaxZ >= MinZ && MaxZ <= 1,
					"Invalid Metal viewport bounds.");
				RenderEncoder->setViewport(MTL::Viewport{
					MinX, MinY, MaxX - MinX, MaxY - MinY, MinZ, MaxZ});
				RHISetScissor(MinX, MinY, MaxX - MinX, MaxY - MinY);
			}
			auto RHISetScissor(float MinX, float MinY,
				float Width, float Height) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && std::isfinite(MinX)
					&& std::isfinite(MinY) && std::isfinite(Width)
					&& std::isfinite(Height) && MinX >= 0 && MinY >= 0
					&& Width > 0 && Height > 0
					&& MinX + Width <= RenderWidth
					&& MinY + Height <= RenderHeight,
					"Invalid Metal scissor bounds.");
				RenderEncoder->setScissorRect(MTL::ScissorRect{
					static_cast<NS::UInteger>(MinX),
					static_cast<NS::UInteger>(MinY),
					static_cast<NS::UInteger>(Width),
					static_cast<NS::UInteger>(Height)});
			}
			auto RHISetDepthBias(float ConstantFactor, float Clamp,
				float SlopeFactor) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && GraphicsPipeline
					&& GraphicsPipeline->GetRasterizer().bEnableDepthBias
					&& std::isfinite(ConstantFactor) && std::isfinite(Clamp)
					&& std::isfinite(SlopeFactor),
					"Metal depth bias requires an active depth-bias pipeline and finite values.");
				RenderEncoder->setDepthBias(ConstantFactor, SlopeFactor, Clamp);
			}
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& State) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				auto* Pipeline = dynamic_cast<FMetalGraphicsPipelineState*>(&State);
				requiref(RenderEncoder && Pipeline
					&& Pipeline->MatchesRenderTargets(CurrentRenderTargetLayout)
					&& (bHasStencilPlane || !Pipeline->UsesStencil()),
					"Metal graphics pipeline does not match the active render pass.");
				GraphicsPipeline = Pipeline;
				GraphicsParameters.Reset(Pipeline->GetBindingPlan());
				GraphicsBufferAllocations.assign(Pipeline->GetBindingPlan()->Parameters.size(), {});
				RenderEncoder->setRenderPipelineState(Pipeline->GetPipeline());
				RenderEncoder->setDepthStencilState(Pipeline->GetDepthStencil());
				RenderEncoder->setBlendColor(0.0f, 0.0f, 0.0f, 0.0f);
				const auto& Raster = Pipeline->GetRasterizer();
				RenderEncoder->setStencilReferenceValue(Pipeline->GetStencilReference());
				RenderEncoder->setTriangleFillMode(Raster.PolygonMode == ERHIPolygonMode::Line
					? MTL::TriangleFillModeLines : MTL::TriangleFillModeFill);
				RenderEncoder->setDepthClipMode(Raster.bEnableDepthClamp ? MTL::DepthClipModeClamp : MTL::DepthClipModeClip);
				RenderEncoder->setCullMode(Raster.CullMode == ERHICullMode::None
					? MTL::CullModeNone : Raster.CullMode == ERHICullMode::Front
						? MTL::CullModeFront : MTL::CullModeBack);
				RenderEncoder->setFrontFacingWinding(Raster.FrontFace == ERHIFrontFace::Clockwise
						? MTL::WindingClockwise : MTL::WindingCounterClockwise);
				RenderEncoder->setDepthBias(0.0f, 0.0f, 0.0f);
				Active->ResourceOwners.emplace_back(Pipeline);
			}
			auto RHISetComputePipelineState(FRHIComputePipelineState& State) -> void override
			{
				CheckRHIExecutionThread();
				requiref(Active && !RenderEncoder,
					"Metal compute pipeline requires an active submission outside a render pass.");
				auto* Pipeline = dynamic_cast<FMetalComputePipelineState*>(&State);
				requiref(Pipeline, "Metal compute pipeline belongs to another backend.");
				ComputePipeline = Pipeline;
				ComputeParameters.Reset(Pipeline->GetBindingPlan());
				ComputeBufferAllocations.assign(Pipeline->GetBindingPlan()->Parameters.size(), {});
			}
			auto RHIBindVertexBuffer(uint32 Stream, FRHIBuffer* Resource,
				uint32 Offset) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder, "Metal vertex binding requires a render pass.");
				requiref(Stream < ShaderFormat::FirstMetalVertexResourceBuffer, "Metal vertex stream overlaps shader resource slots.");
				if (!Resource)
				{
					RenderEncoder->setVertexBuffer(nullptr, 0, Stream);
					BoundVertexStreams &= ~uint16(1u << Stream);
					return;
				}
				requiref(IsBufferResource(Resource)
					&& EnumHasAnyFlags(Resource->GetUsage(),
						EBufferUsageFlags::VertexBuffer)
					&& Offset <= Resource->GetSize(),
					"Invalid Metal vertex buffer binding.");
				auto* Buffer = dynamic_cast<FMetalBuffer*>(Resource);
				requiref(Buffer && Buffer->GetHandle(),
					"Metal vertex buffer has no native allocation.");
				RenderEncoder->setVertexBuffer(Buffer->GetHandle(), Offset, Stream);
				BoundVertexStreams |= uint16(1u << Stream);
				Active->NativeResources.push_back(NS::RetainPtr(Buffer->GetHandle()));
				Active->ResourceOwners.emplace_back(Buffer);
			}
			auto RHIBindIndexBuffer(FRHIBuffer* Resource, uint32 Offset) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && Resource
					&& IsBufferResource(Resource)
					&& EnumHasAnyFlags(Resource->GetUsage(),
						EBufferUsageFlags::IndexBuffer)
					&& (Resource->GetStride() == 2 || Resource->GetStride() == 4)
					&& Offset % Resource->GetStride() == 0
					&& Offset < Resource->GetSize(),
					"Invalid Metal index buffer binding.");
				IndexBuffer = Resource;
				IndexBufferOffset = Offset;
				Active->NativeResources.push_back(NS::RetainPtr(
					static_cast<FMetalBuffer*>(Resource)->GetHandle()));
				Active->ResourceOwners.emplace_back(Resource);
			}
			void RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) override
			{
				CheckRHIExecutionThread();
				require(Active && !RenderEncoder && Barrier.Before != Barrier.After);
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
					Active->ResourceOwners.emplace_back(Resource);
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
				auto Encoder = BeginBlit(Active->Command, "CopyBuffer");
				requiref(static_cast<bool>(Encoder), "Metal buffer copy encoder creation failed.");
				for (const auto& Region : Regions)
					Encoder->copyFromBuffer(
						SourceBuffer->GetHandle(),
						Region.SourceOffset,
						DestinationBuffer->GetHandle(),
						Region.DestinationOffset,
						Region.Size);
				Labels.End(*Encoder.get());
				Active->NativeResources.push_back(NS::RetainPtr(SourceBuffer->GetHandle()));
				Active->NativeResources.push_back(NS::RetainPtr(DestinationBuffer->GetHandle()));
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
				auto Encoder = BeginBlit(Active->Command, "CopyBufferToTexture");
				requiref(static_cast<bool>(Encoder), "Metal texture upload encoder creation failed.");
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
				Labels.End(*Encoder.get());
				Active->NativeResources.push_back(NS::RetainPtr(Buffer->GetHandle()));
				Active->NativeResources.push_back(NS::RetainPtr(Texture->GetHandle()));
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
				auto Encoder = BeginBlit(Active->Command, "CopyTextureToBuffer");
				requiref(static_cast<bool>(Encoder), "Metal texture readback encoder creation failed.");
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
				Labels.End(*Encoder.get());
				Active->NativeResources.push_back(NS::RetainPtr(Texture->GetHandle()));
				Active->NativeResources.push_back(NS::RetainPtr(Buffer->GetHandle()));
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
				auto Encoder = BeginBlit(Active->Command, "CopyTexture");
				requiref(static_cast<bool>(Encoder), "Metal texture copy encoder creation failed.");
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
				Labels.End(*Encoder.get());
				Active->NativeResources.push_back(NS::RetainPtr(SourceTexture->GetHandle()));
				Active->NativeResources.push_back(NS::RetainPtr(DestinationTexture->GetHandle()));
			}
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset,
			const FRHIBufferUploadData& Data) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(State && !RenderEncoder && Buffer
					&& Offset <= Buffer->GetSize()
					&& Data.GetSize() <= Buffer->GetSize() - Offset,
					"Metal buffer upload exceeds its target range.");
				const bool bImplicitUpload = !Active;
				if (bImplicitUpload)
				{
					FMetalPendingSubmission Submission;
					Submission.Command = NS::RetainPtr(State->Queue->commandBuffer());
					requiref(static_cast<bool>(Submission.Command),
						"Metal implicit buffer upload command allocation failed.");
					if (StorageOwner) Submission.StorageOwners.push_back(StorageOwner);
					Active.emplace(std::move(Submission));
				}
				auto StagingOwner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferUpload, Data.GetSize());
				auto* Staging = StagingOwner.get();
				if (!Staging) RHITerminateOnFailure("Metal native allocation", "Metal buffer upload staging allocation failed.");
				Data.CopyTo(Staging->contents());
				auto* Target = static_cast<FMetalBuffer*>(Buffer);
				auto Encoder = BeginBlit(Active->Command, "UploadBuffer");
				requiref(static_cast<bool>(Encoder), "Metal buffer upload encoder creation failed.");
				Encoder->copyFromBuffer(Staging, 0, Target->GetHandle(), Offset, Data.GetSize());
				Labels.End(*Encoder.get());
				State->Diagnostics->RecordTransfer(true, Data.GetSize());
				RecordValidationAccess({Target}, ERHIAccess::TransferWrite);
				Active->NativeResources.push_back(NS::RetainPtr(Staging));
				Active->NativeResources.push_back(NS::RetainPtr(Target->GetHandle()));
				Active->ResourceOwners.emplace_back(Buffer);
				if (bImplicitUpload)
				{
					std::lock_guard Lock(State->Mutex);
					Active->Producer = State->Timeline->CreateSyncPoint();
					requiref(Active->Producer,
						"Metal implicit buffer upload could not reserve its queue.");
					QueueActiveSubmission();
				}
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
			auto RHIUpdateTexture2D(FRHITexture* Texture, uint32 MipIndex,
			uint32 ArraySlice, const FUpdateTextureRegion2D& Region,
			uint32 SourcePitch, FByteView SourceData) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(State && Texture
					&& (Texture->GetDimension() == ETextureDimension::Texture2D
						|| Texture->GetDimension() == ETextureDimension::Texture2DArray
						|| Texture->GetDimension() == ETextureDimension::TextureCube
						|| Texture->GetDimension() == ETextureDimension::TextureCubeArray)
					&& ToMetalPixelFormat(Texture->GetFormat()) != MTL::PixelFormatInvalid,
					"Metal texture upload requires a supported destination texture.");
				const FRHITextureDesc Desc = GetTextureUploadDesc(*Texture);
				requiref(ValidateTexture2DUpdate(Desc, MipIndex, ArraySlice,
					Region, SourcePitch).has_value(), "Invalid Metal texture upload region.");
				const FUpdateTextureRegion3D SourceRegion3D{Region.DestX, Region.DestY, 0,
					Region.SrcX, Region.SrcY, 0, Region.Width, Region.Height, 1};
				const auto Layout = ComputeTextureUploadLayout(Texture->GetFormat(),
					SourceRegion3D, SourcePitch, 0, SourceData.size());
				requiref(Layout, "Invalid Metal upload source: {}", ToString(Layout.error()));
				const NS::UInteger RowPitch = Layout->RowPitch;
				const NS::UInteger ByteCount = Layout->Size;
				auto StagingOwner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferUpload, ByteCount);
				auto* Staging = StagingOwner.get();
				if (!Staging) RHITerminateOnFailure("Metal native allocation", "Metal texture upload staging allocation failed.");
				auto* TargetBytes = static_cast<std::byte*>(Staging->contents());
				CopyTextureUploadData(*Layout, SourceData, {TargetBytes, Layout->Size});
				if (!Active) RHISubmitCommands();
				auto Command = Active ? Active->Command : NS::RetainPtr(State->Queue->commandBuffer());
				requiref(static_cast<bool>(Command), "Metal texture upload command allocation failed.");
				auto Encoder = BeginBlit(Command, "UploadTexture");
				requiref(static_cast<bool>(Encoder), "Metal texture upload encoder creation failed.");
				auto* Native = static_cast<FMetalTexture*>(Texture)->GetHandle();
				Encoder->copyFromBuffer(
					Staging,
					0,
					RowPitch,
					ByteCount,
					MTL::Size::Make(Region.Width, Region.Height, 1),
					Native,
					ArraySlice,
					MipIndex,
					MTL::Origin::Make(Region.DestX, Region.DestY, 0));
				Labels.End(*Encoder.get());
				State->Diagnostics->RecordTransfer(true, ByteCount);
				if (Active)
				{
					Active->NativeResources.push_back(NS::RetainPtr(Staging));
					Active->NativeResources.push_back(NS::RetainPtr(Native));
					return;
				}
				auto Owners = std::make_shared<FMetalSubmissionOwners>();
				Owners->NativeResources.push_back(NS::RetainPtr(Native));
				Owners->NativeResources.push_back(StagingOwner);
				CommitStandalone(Command, Owners);
			}
			auto RHIUpdateTexture3D(FRHITexture* Texture, uint32 MipIndex,
			const FUpdateTextureRegion3D& Region, uint32 SourceRowPitch,
			uint32 SourceDepthPitch, FByteView SourceData) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(State && Texture && Texture->GetDimension() == ETextureDimension::Texture3D
					&& ToMetalPixelFormat(Texture->GetFormat()) != MTL::PixelFormatInvalid
					&& EnumHasAnyFlags(Texture->GetFlags(), ETextureCreateFlags::DestinationCopy),
					"Metal volume upload requires a supported destination texture.");
				const FRHITextureDesc Desc = GetTextureUploadDesc(*Texture);
				requiref(ValidateTexture3DUpdate(Desc, MipIndex, Region,
					SourceRowPitch, SourceDepthPitch).has_value(),
					"Invalid Metal volume upload region.");
				const auto Layout = ComputeTextureUploadLayout(Texture->GetFormat(),
					Region, SourceRowPitch, SourceDepthPitch, SourceData.size());
				requiref(Layout, "Invalid Metal volume upload source: {}", ToString(Layout.error()));
				const NS::UInteger RowPitch = Layout->RowPitch;
				const NS::UInteger ImagePitch = Layout->DepthPitch;
				const NS::UInteger ByteCount = Layout->Size;
				auto StagingOwner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferUpload, ByteCount);
				auto* Staging = StagingOwner.get();
				if (!Staging) RHITerminateOnFailure("Metal native allocation", "Metal volume upload staging allocation failed.");
				auto* TargetBytes = static_cast<std::byte*>(Staging->contents());
				CopyTextureUploadData(*Layout, SourceData, {TargetBytes, Layout->Size});
				if (!Active) RHISubmitCommands();
				auto Command = Active ? Active->Command : NS::RetainPtr(State->Queue->commandBuffer());
				requiref(static_cast<bool>(Command), "Metal volume upload command allocation failed.");
				auto Encoder = BeginBlit(Command, "UploadVolume");
				requiref(static_cast<bool>(Encoder), "Metal volume upload encoder creation failed.");
				auto* Native = static_cast<FMetalTexture*>(Texture)->GetHandle();
				Encoder->copyFromBuffer(
					Staging,
					0,
					RowPitch,
					ImagePitch,
					MTL::Size::Make(Region.Width, Region.Height, Region.Depth),
					Native,
					0,
					MipIndex,
					MTL::Origin::Make(Region.DestX, Region.DestY, Region.DestZ));
				Labels.End(*Encoder.get());
				State->Diagnostics->RecordTransfer(true, ByteCount);
				if (Active)
				{
					Active->NativeResources.push_back(NS::RetainPtr(Staging));
					Active->NativeResources.push_back(NS::RetainPtr(Native));
					return;
				}
				auto Owners = std::make_shared<FMetalSubmissionOwners>();
				Owners->NativeResources.push_back(NS::RetainPtr(Native));
				Owners->NativeResources.push_back(StagingOwner);
				CommitStandalone(Command, Owners);
			}
			auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex,
			uint32 ArraySlice, FByteBuffer& OutData) -> bool override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				OutData.clear();
				if (!State || Active || !Texture || MipIndex >= Texture->GetNumMips()
					|| ArraySlice >= Texture->GetArraySize()
					|| (Texture->GetDimension() != ETextureDimension::Texture2D
						&& Texture->GetDimension() != ETextureDimension::Texture2DArray
						&& Texture->GetDimension() != ETextureDimension::TextureCube
						&& Texture->GetDimension() != ETextureDimension::TextureCubeArray)
					|| ToMetalPixelFormat(Texture->GetFormat()) == MTL::PixelFormatInvalid
					|| !EnumHasAnyFlags(Texture->GetFlags(), ETextureCreateFlags::CPUReadback))
					return false;
				RHISubmitCommands();
				const NS::UInteger Width = std::max(1u, Texture->GetSizeX() >> MipIndex);
				const NS::UInteger Height = std::max(1u, Texture->GetSizeY() >> MipIndex);
				const auto Layout = GetPixelFormatLayout(Texture->GetFormat(), Width, Height);
				const NS::UInteger RowPitch = Layout.RowPitch;
				const NS::UInteger ByteCount = Layout.DataSize;
				auto ReadbackOwner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferReadback, ByteCount);
				auto* Readback = ReadbackOwner.get();
				auto Command = NS::RetainPtr(State->Queue->commandBuffer());
				if (!Readback || !Command) RHITerminateOnFailure("Metal readback allocation", "native buffer/command allocation failed");
				auto Encoder = BeginBlit(Command, "ReadTexture");
				if (!Encoder) return false;
				Encoder->copyFromTexture(
					static_cast<FMetalTexture*>(Texture)->GetHandle(),
					ArraySlice,
					MipIndex,
					MTL::Origin::Make(0, 0, 0),
					MTL::Size::Make(Width, Height, 1),
					Readback,
					0,
					RowPitch,
					ByteCount);
				Labels.End(*Encoder.get());
				State->Diagnostics->RecordTransfer(false, ByteCount);
				CommitStandalone(Command, State->Diagnostics->bEnabled ? std::make_shared<FMetalSubmissionOwners>() : nullptr);
				{
					const FMetalDiagnostics::FWait Wait(*State->Diagnostics);
					Command->waitUntilCompleted();
				}
				if (Command->status() != MTL::CommandBufferStatusCompleted) return false;
				const auto* Bytes = static_cast<const std::byte*>(Readback->contents());
				if (!Bytes) return false;
				OutData.assign(Bytes, Bytes + ByteCount);
				return true;
			}
			auto RHIEnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				if (!Request) return;
				if (Request->GetState() != ERHIGPUReadbackState::Pending) { Request->Abandon(); return; }
				if (!State || !Active || !Source || !NumBytes || NumBytes > 64u * 1024 * 1024
					|| Offset > Source->GetSize() || NumBytes > Source->GetSize() - Offset) { Request->Fail(); return; }
				NS::SharedPtr<MTL::Buffer> Owner;
				{
					std::lock_guard Lock(State->Mutex);
					if (State->PendingBufferReadbacks >= 8 || NumBytes > 64ull * 1024 * 1024 - State->PendingReadbackBytes) { Request->Fail(); return; }
					const auto Reusable = std::ranges::find_if(State->FreeReadbackBuffers, [&](const auto& Buffer) { return Buffer->length() >= NumBytes && Buffer->length() <= 64ull * 1024 * 1024 - State->PendingReadbackBytes; });
					if (Reusable != State->FreeReadbackBuffers.end()) { Owner = std::move(*Reusable); State->FreeReadbackBuffers.erase(Reusable); State->CachedReadbackBytes -= Owner->length(); }
					else Owner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferReadback, NumBytes);
					if (!Owner) RHITerminateOnFailure("Metal buffer readback", "native allocation failed");
					++State->PendingBufferReadbacks; State->PendingReadbackBytes += Owner->length();
				}
				auto Encoder = BeginBlit(Active->Command, "ReadBuffer");
				if (!Owner || !Encoder) RHITerminateOnFailure("Metal buffer readback", "native allocation failed");
				auto* Native = static_cast<FMetalBuffer*>(Source)->GetHandle();
				Encoder->copyFromBuffer(Native, Offset, Owner.get(), 0, NumBytes);
				Labels.End(*Encoder.get());
				State->Diagnostics->RecordTransfer(false, NumBytes);
				Active->NativeResources.push_back(NS::RetainPtr(Native));
				Active->NativeResources.push_back(NS::RetainPtr(Owner.get()));
				Active->Readbacks.push_back({std::move(Owner), NumBytes, std::move(Request), State});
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
				if (!State || !Texture || MipIndex >= Texture->GetNumMips()
					|| ArraySlice >= Texture->GetArraySize()
					|| (Texture->GetDimension() != ETextureDimension::Texture2D
						&& Texture->GetDimension() != ETextureDimension::Texture2DArray
						&& Texture->GetDimension() != ETextureDimension::TextureCube
						&& Texture->GetDimension() != ETextureDimension::TextureCubeArray)
					|| ToMetalPixelFormat(Texture->GetFormat()) == MTL::PixelFormatInvalid
					|| !EnumHasAnyFlags(Texture->GetFlags(), ETextureCreateFlags::CPUReadback))
				{
					Request->Fail();
					return;
				}
				if (!Active) RHISubmitCommands();
				const NS::UInteger Width = std::max(1u, Texture->GetSizeX() >> MipIndex);
				const NS::UInteger Height = std::max(1u, Texture->GetSizeY() >> MipIndex);
				const auto Layout = GetPixelFormatLayout(Texture->GetFormat(), Width, Height);
				const NS::UInteger RowPitch = Layout.RowPitch;
				const NS::UInteger ByteCount = Layout.DataSize;
				auto ReadbackOwner = State->SharedBuffers->Allocate(ERHIMemoryAllocationClass::TransferReadback, ByteCount);
				auto* Readback = ReadbackOwner.get();
				auto Command = Active ? Active->Command : NS::RetainPtr(State->Queue->commandBuffer());
				auto Encoder = BeginBlit(Command, "ReadTexture");
				if (!Readback || !Encoder)
					RHITerminateOnFailure("Metal readback allocation", "native buffer/encoder allocation failed");
				auto* Native = static_cast<FMetalTexture*>(Texture)->GetHandle();
				Encoder->copyFromTexture(
					Native,
					ArraySlice,
					MipIndex,
					MTL::Origin::Make(0, 0, 0),
					MTL::Size::Make(Width, Height, 1),
					Readback,
					0,
					RowPitch,
					ByteCount);
				Labels.End(*Encoder.get());
				State->Diagnostics->RecordTransfer(false, ByteCount);
				if (Active)
				{
					Active->NativeResources.push_back(NS::RetainPtr(Native));
					Active->NativeResources.push_back(NS::RetainPtr(Readback));
					Active->Readbacks.push_back({ReadbackOwner, ByteCount, std::move(Request)});
					return;
				}
				auto Owners = std::make_shared<FMetalSubmissionOwners>();
				Owners->NativeResources.push_back(NS::RetainPtr(Native));
				Owners->Readbacks.push_back({ReadbackOwner, ByteCount, Request});
				CommitStandalone(Command, Owners);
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
				FMetalParameterState* Values = nullptr;
				FBoundBufferAllocations* Allocations = nullptr;
				EShaderStageFlags Stage;
				if (RenderEncoder)
				{
					require(GraphicsPipeline && Shader);
					require(Shader->GetFrequency() == EShaderFrequency::Vertex || Shader->GetFrequency() == EShaderFrequency::Fragment);
					Stage = Shader->GetFrequency() == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment;
					Values = &GraphicsParameters; Allocations = &GraphicsBufferAllocations;
				}
				else
				{
					require(Active && ComputePipeline && Shader && Shader->GetFrequency() == EShaderFrequency::Compute);
					Stage = EShaderStageFlags::Compute; Values = &ComputeParameters; Allocations = &ComputeBufferAllocations;
				}
				// Validate the entire batch before changing any retained state.
				for (const auto& Parameter : Parameters)
					requiref(Values->Find(Parameter, Stage).has_value(), "Invalid Metal shader parameter update.");
				for (const auto& Parameter : Parameters)
				{
					const uint32 Index = *Values->Find(Parameter, Stage);
					CaptureBufferAllocation(Parameter, (*Allocations)[Index]);
					Values->Write(Index, Parameter);
				}
			}

			auto RHIDispatch(uint32 X, uint32 Y, uint32 Z) -> void override
			{
				CheckRHIExecutionThread();
				EncodeComputeDispatch(X, Y, Z, nullptr, 0);
			}
			auto RHIDispatchIndirect(FRHIBuffer* ArgumentBuffer,
				uint64 Offset) -> void override
			{
				CheckRHIExecutionThread();
				requiref(ArgumentBuffer
					&& EnumHasAnyFlags(ArgumentBuffer->GetUsage(),
						EBufferUsageFlags::DrawIndirect)
					&& Offset <= ArgumentBuffer->GetSize()
					&& sizeof(FRHIDispatchIndirectArguments)
						<= ArgumentBuffer->GetSize() - Offset,
					"Metal indirect dispatch requires a valid argument buffer.");
				EncodeComputeDispatch(0, 0, 0, ArgumentBuffer, Offset);
			}
			auto EncodeComputeDispatch(uint32 X, uint32 Y, uint32 Z,
				FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void
			{
				const FMetalAutoreleasePool Pool;
				auto* Pipeline = static_cast<FMetalComputePipelineState*>(
					ComputePipeline.GetReference());
				requiref(Active && !RenderEncoder && Pipeline
					&& (ArgumentBuffer || (X && Y && Z))
					&& ComputeParameters.IsComplete(),
					"Invalid Metal compute dispatch state.");
				auto Encoder = NS::RetainPtr(Active->Command->computeCommandEncoder());
				requiref(static_cast<bool>(Encoder), "Metal compute encoder creation failed.");
				Labels.Begin(*Active->Command.get(), *Encoder.get(), "Compute");
				Encoder->setComputePipelineState(Pipeline->GetPipeline());
				for (const auto& Operation : ComputeParameters.OperationsForSubmission())
				{
					const auto& Parameter = ComputeParameters.Get(Operation.ParameterIndex);
					const uint32 Slot = Operation.NativeSlot;
					if (ShaderFormat::MetalBindingSpace(Parameter.Type) == ShaderFormat::EMetalBindingSpace::Buffer)
					{
						if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
						{
							const auto& Allocation = ComputeBufferAllocations[Operation.ParameterIndex];
							require(Allocation && Allocation->Handle);
							Active->StorageOwners.push_back(Allocation);
							Active->NativeResources.push_back(NS::RetainPtr(Allocation->Handle.get()));
							Encoder->setBuffer(Allocation->Handle.get(), Parameter.Offset, Slot);
							Active->ResourceOwners.emplace_back(Parameter.Resource);
							continue;
						}
						const auto [Handle, Offset] = ResolveBufferBinding(Parameter);
						Encoder->setBuffer(Handle, Offset, Slot);
					}
					else if (ShaderFormat::MetalBindingSpace(Parameter.Type) == ShaderFormat::EMetalBindingSpace::Texture)
					{
						auto* Texture = GetShaderTexture(Parameter);
						Encoder->setTexture(Texture, Slot);
						Active->NativeResources.push_back(NS::RetainPtr(Texture));
					}
					else if (Parameter.Type == ERHIBindingType::Sampler)
					{
						requiref(Parameter.Resource->GetResourceType()
							== ERHIResourceType::Sampler,
							"Metal compute sampler binding requires a sampler.");
						auto* Sampler = dynamic_cast<FMetalSampler*>(
							static_cast<FRHISampler*>(Parameter.Resource));
						requiref(Sampler, "Metal compute sampler belongs to another backend.");
						Encoder->setSamplerState(Sampler->GetHandle(), Slot);
					}
					else Unsupported();
					Active->ResourceOwners.emplace_back(Parameter.Resource);
				}
				Active->ResourceOwners.emplace_back(Pipeline);
				const auto Group = Pipeline->GetShader()->GetComputeThreadGroupSize();
				if (ArgumentBuffer)
				{
					auto* Buffer = static_cast<FMetalBuffer*>(ArgumentBuffer);
					Encoder->dispatchThreadgroups(
						Buffer->GetHandle(),
						Offset,
						MTL::Size::Make(Group[0], Group[1], Group[2]));
					Active->NativeResources.push_back(NS::RetainPtr(Buffer->GetHandle()));
					Active->ResourceOwners.emplace_back(ArgumentBuffer);
				}
				else Encoder->dispatchThreadgroups(
					MTL::Size::Make(X, Y, Z),
					MTL::Size::Make(Group[0], Group[1], Group[2]));
				Labels.End(*Encoder.get());
			}
			auto RHIDraw(const FRHIDrawArguments& Args) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && GraphicsPipeline && Args.VertexCount
					&& Args.InstanceCount
					&& (BoundVertexStreams
						& GraphicsPipeline->GetRequiredVertexStreams())
						== GraphicsPipeline->GetRequiredVertexStreams(),
					"Metal draw requires a render pipeline and nonempty arguments.");
				BindGraphicsParameters();
				RenderEncoder->drawPrimitives(
					GraphicsPipeline->GetPrimitiveType(),
					Args.FirstVertex,
					Args.VertexCount,
					Args.InstanceCount,
					Args.FirstInstance);
			}
			auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Args) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && GraphicsPipeline && IndexBuffer
					&& Args.IndexCount && Args.InstanceCount
					&& (BoundVertexStreams
						& GraphicsPipeline->GetRequiredVertexStreams())
						== GraphicsPipeline->GetRequiredVertexStreams(),
					"Metal indexed draw requires complete pipeline and buffer state.");
				const uint64 ByteOffset = uint64(IndexBufferOffset)
					+ uint64(Args.FirstIndex) * IndexBuffer->GetStride();
				requiref(ByteOffset <= IndexBuffer->GetSize()
					&& uint64(Args.IndexCount) * IndexBuffer->GetStride()
						<= IndexBuffer->GetSize() - ByteOffset,
					"Metal indexed draw exceeds its index buffer.");
				BindGraphicsParameters();
				RenderEncoder->drawIndexedPrimitives(GraphicsPipeline->GetPrimitiveType(), Args.IndexCount, IndexBuffer->GetStride() == 2
						? MTL::IndexTypeUInt16 : MTL::IndexTypeUInt32, static_cast<FMetalBuffer*>(
						IndexBuffer.GetReference())->GetHandle(), ByteOffset, Args.InstanceCount, Args.VertexOffset, Args.FirstInstance);
			}
			auto RHIDrawIndirect(FRHIBuffer* ArgumentBuffer,
				uint64 Offset) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && GraphicsPipeline && ArgumentBuffer
					&& EnumHasAnyFlags(ArgumentBuffer->GetUsage(),
						EBufferUsageFlags::DrawIndirect)
					&& Offset <= ArgumentBuffer->GetSize()
					&& sizeof(FRHIDrawIndirectArguments)
						<= ArgumentBuffer->GetSize() - Offset
					&& (BoundVertexStreams
						& GraphicsPipeline->GetRequiredVertexStreams())
						== GraphicsPipeline->GetRequiredVertexStreams(),
					"Metal indirect draw requires complete pipeline and arguments.");
				auto* Buffer = static_cast<FMetalBuffer*>(ArgumentBuffer);
				BindGraphicsParameters();
				RenderEncoder->drawPrimitives(GraphicsPipeline->GetPrimitiveType(), Buffer->GetHandle(), Offset);
				Active->NativeResources.push_back(NS::RetainPtr(Buffer->GetHandle()));
				Active->ResourceOwners.emplace_back(ArgumentBuffer);
			}
			auto RHIDrawIndexedIndirect(FRHIBuffer* ArgumentBuffer,
				uint64 Offset) -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				requiref(RenderEncoder && GraphicsPipeline && IndexBuffer
					&& ArgumentBuffer
					&& EnumHasAnyFlags(ArgumentBuffer->GetUsage(),
						EBufferUsageFlags::DrawIndirect)
					&& Offset <= ArgumentBuffer->GetSize()
					&& sizeof(FRHIDrawIndexedIndirectArguments)
						<= ArgumentBuffer->GetSize() - Offset
					&& (BoundVertexStreams
						& GraphicsPipeline->GetRequiredVertexStreams())
						== GraphicsPipeline->GetRequiredVertexStreams(),
					"Metal indexed indirect draw requires complete state.");
				auto* Buffer = static_cast<FMetalBuffer*>(ArgumentBuffer);
				BindGraphicsParameters();
				RenderEncoder->drawIndexedPrimitives(GraphicsPipeline->GetPrimitiveType(), IndexBuffer->GetStride() == 2
						? MTL::IndexTypeUInt16 : MTL::IndexTypeUInt32, static_cast<FMetalBuffer*>(
						IndexBuffer.GetReference())->GetHandle(), IndexBufferOffset, Buffer->GetHandle(), Offset);
				Active->NativeResources.push_back(NS::RetainPtr(Buffer->GetHandle()));
				Active->ResourceOwners.emplace_back(ArgumentBuffer);
			}
		private:
			auto BeginBlit(const NS::SharedPtr<MTL::CommandBuffer>& Command, const char* Name) -> NS::SharedPtr<MTL::BlitCommandEncoder>
			{
				auto Encoder = NS::RetainPtr(Command ? Command->blitCommandEncoder() : nullptr);
				if (Encoder) Labels.Begin(*Command.get(), *Encoder.get(), Name);
				return Encoder;
			}

			void CommitStandalone(const NS::SharedPtr<MTL::CommandBuffer>& Command,
				const std::shared_ptr<FMetalSubmissionOwners>& Owners)
			{
				FlushValidationForSubmit();
				if (Owners)
				{
					std::lock_guard Lock(State->Mutex);
					TrackMetalSubmission(State, *Command.get(), {}, Owners);
				}
				Command->commit();
			}

			auto QueueActiveSubmission() -> void
			{
				for (const auto& Interval : OpenTimingQueries)
				{
					// A marker inside this buffer already defines a partial boundary.
					if (std::ranges::any_of(Active->TimingSamples, [&](const auto& Sample) {
						return Sample.Interval == Interval;
					})) continue;
					Interval->AddSubmission();
					Active->TimingSamples.push_back({Interval, true});
				}
				Pending.push_back(std::move(*Active));
				Active.reset();
			}

			auto RecordTimingSample(FMetalGPUTimingQuery& Query, bool bEnd) -> void
			{
				const FMetalAutoreleasePool Pool;
				requiref(State && !RenderEncoder, "Metal timing samples require a closed encoder.");
				const bool bStandalone = !Active;
				if (bStandalone)
				{
					FMetalPendingSubmission Submission;
					Submission.Command = NS::RetainPtr(State->Queue->commandBuffer());
					require(Submission.Command);
					Active.emplace(std::move(Submission));
				}
				auto Desc = NS::TransferPtr(MTL::BlitPassDescriptor::alloc()->init());
				auto* Attachment = Desc->sampleBufferAttachments()->object(0);
				Attachment->setSampleBuffer(Query.Pool->Buffer.get());
				Attachment->setStartOfEncoderSampleIndex(Query.Slot * 2 + (bEnd ? 1 : 0));
				Attachment->setEndOfEncoderSampleIndex(MTL::CounterDontSample);
				auto Encoder = NS::RetainPtr(Active->Command->blitCommandEncoder(Desc.get()));
				require(Encoder);
				Labels.Begin(*Active->Command.get(), *Encoder.get(), "Timestamp");
				// Metal elides empty encoders, including their timestamp attachments.
				Encoder->fillBuffer(Query.Pool->Marker.get(), NS::Range::Make(0, 4), bEnd ? 1 : 0);
				Labels.End(*Encoder.get());
				if (!bEnd) OpenTimingQueries.back()->AddSubmission();
				Active->TimingSamples.push_back({OpenTimingQueries.back(), bStandalone});
				if (bStandalone)
				{
					std::lock_guard Lock(State->Mutex);
					Active->Producer = State->Timeline->CreateSyncPoint();
					require(Active->Producer);
					QueueActiveSubmission();
				}
			}
			struct FBufferBinding
			{
				MTL::Buffer* Handle;
				uint64 Offset;
			};

			static auto CaptureBufferAllocation(const FRHIShaderParameterResource& Parameter,
				std::shared_ptr<FMetalUniformAllocation>& Snapshot) -> void
			{
				if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
				{
					Snapshot = static_cast<FMetalUniformBuffer*>(Parameter.Resource)->GetAllocation();
					return;
				}
				Snapshot.reset();
			}

			auto ResolveBufferBinding(const FRHIShaderParameterResource& Parameter) -> FBufferBinding
			{
				const auto [Backing, Range] = ResolveShaderBufferBinding(Parameter);
				requiref(IsBufferBinding(Parameter.Type)
						? Range.Type == ERHIBufferViewType::StructuredStorage || Range.Type == ERHIBufferViewType::ByteAddressStorage
						: Range.Type == ERHIBufferViewType::Uniform,
					"Metal buffer range is incompatible with its binding type.");
				const uint64 Offset = Range.Offset;
				requiref(Offset <= Backing->GetSize() && Range.Size <= Backing->GetSize() - Offset,
					"Metal buffer binding exceeds its allocation.");
				auto* Buffer = dynamic_cast<FMetalBuffer*>(Backing);
				requiref(Buffer && Buffer->GetHandle(),
					"Metal buffer binding has no native buffer.");
				Active->NativeResources.push_back(NS::RetainPtr(Buffer->GetHandle()));
				return {Buffer->GetHandle(), Offset};
			}

			auto BindGraphicsParameters() -> void
			{
				requiref(GraphicsParameters.IsComplete(), "Metal graphics shader bindings are incomplete.");
				for (const auto& Operation : GraphicsParameters.OperationsForSubmission())
				{
					const auto& Parameter = GraphicsParameters.Get(Operation.ParameterIndex);
					const auto Stage = Operation.Stage;
					const uint32 Slot = Operation.NativeSlot;
					if (ShaderFormat::MetalBindingSpace(Parameter.Type) == ShaderFormat::EMetalBindingSpace::Texture)
					{
						auto* Texture = GetShaderTexture(Parameter);
						if (Stage == EShaderStageFlags::Vertex)
							RenderEncoder->setVertexTexture(Texture, Slot);
						else RenderEncoder->setFragmentTexture(Texture, Slot);
						Active->NativeResources.push_back(NS::RetainPtr(Texture));
					}
					else if (Parameter.Type == ERHIBindingType::Sampler)
					{
						requiref(Parameter.Resource->GetResourceType()
							== ERHIResourceType::Sampler,
							"Metal graphics sampler binding requires a sampler.");
						auto* Sampler = dynamic_cast<FMetalSampler*>(
							static_cast<FRHISampler*>(Parameter.Resource));
						requiref(Sampler,
							"Metal graphics sampler belongs to another backend.");
						if (Stage == EShaderStageFlags::Vertex)
							RenderEncoder->setVertexSamplerState(Sampler->GetHandle(), Slot);
						else RenderEncoder->setFragmentSamplerState(Sampler->GetHandle(), Slot);
					}
					else if (ShaderFormat::MetalBindingSpace(Parameter.Type) == ShaderFormat::EMetalBindingSpace::Buffer)
					{
						if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
						{
							const auto& Allocation = GraphicsBufferAllocations[Operation.ParameterIndex];
							require(Allocation && Allocation->Handle);
							Active->StorageOwners.push_back(Allocation);
							Active->NativeResources.push_back(NS::RetainPtr(Allocation->Handle.get()));
							if (Stage == EShaderStageFlags::Vertex)
								RenderEncoder->setVertexBuffer(Allocation->Handle.get(), Parameter.Offset, Slot);
							else RenderEncoder->setFragmentBuffer(Allocation->Handle.get(), Parameter.Offset, Slot);
							Active->ResourceOwners.emplace_back(Parameter.Resource);
							continue;
						}
						const auto [Handle, Offset] = ResolveBufferBinding(Parameter);
						if (Stage == EShaderStageFlags::Vertex)
							RenderEncoder->setVertexBuffer(Handle, Offset, Slot);
						else RenderEncoder->setFragmentBuffer(Handle, Offset, Slot);
					}
					else Unsupported();
					Active->ResourceOwners.emplace_back(Parameter.Resource);
				}
			}
		public:
			auto CancelPending() -> void override
			{
				CheckRHIExecutionThread();
				const FMetalAutoreleasePool Pool;
				if (!State) return;
				CancelSubmissions(*State, Pending);
				Pending.clear();
				if (Active)
					for (const auto& Readback : Active->Readbacks)
						Readback.Request->Abandon();
				if (Active)
					for (const auto& Sample : Active->TimingSamples) Sample.Interval->Complete(false);
				for (const auto& Interval : OpenTimingQueries) Interval->Complete(false);
				OpenTimingQueries.clear();
				if (RenderEncoder) Labels.End(*RenderEncoder.get());
				Active.reset();
				bImplicitRenderSubmission = false;
				RenderEncoder.reset();
				ComputePipeline = nullptr;
				ComputeParameters.Reset();
				ComputeBufferAllocations.clear();
				GraphicsPipeline = nullptr;
				BoundVertexStreams = 0;
				IndexBuffer = nullptr;
				GraphicsParameters.Reset();
				GraphicsBufferAllocations.clear();
				StorageOwner.reset();
				bFrameOpen = false;
			}
		private:
			static auto Unsupported() -> void
			{
				requiref(false, "Metal command execution has not been implemented.");
			}
			std::shared_ptr<FMetalSubmissionState> State;
			std::shared_ptr<void> StorageOwner;
			std::optional<FMetalPendingSubmission> Active;
			bool bImplicitRenderSubmission = false;
			FMetalEncoderLabels Labels;
			bool bFrameOpen = false;
			NS::SharedPtr<MTL::RenderCommandEncoder> RenderEncoder;
			FRHIRenderTargetLayout CurrentRenderTargetLayout;
			bool bHasStencilPlane = false;
			uint32 RenderWidth = 0;
			uint32 RenderHeight = 0;
			TRefCountPtr<FMetalGraphicsPipelineState> GraphicsPipeline;
			uint16 BoundVertexStreams = 0;
			FBufferRHIRef IndexBuffer;
			uint32 IndexBufferOffset = 0;
			FMetalParameterState GraphicsParameters;
			FBoundBufferAllocations GraphicsBufferAllocations;
			TRefCountPtr<FRHIComputePipelineState> ComputePipeline;
			FMetalParameterState ComputeParameters;
			FBoundBufferAllocations ComputeBufferAllocations;
			std::vector<FMetalPendingSubmission> Pending;
			std::vector<std::shared_ptr<FMetalTimingInterval>> OpenTimingQueries;
		};

	}

	void FMetalSubmissionState::Submit(FBatches Batches)
	{
		CheckRHIExecutionThread();
		DURIN_PROFILE_CPU_ZONE_NAMED("Metal.SubmitCommands");
		require(Batches.size() == 1);
		const FMetalAutoreleasePool Pool;
		auto& Sealed = static_cast<FMetalPlatformCommandBatch&>(*Batches.front());
		require(Sealed.State.get() == this);
		std::vector<FRHIGPUSyncPointRef> Signals;
		Signals.reserve(Sealed.Submissions.size());
		for (const auto& Submission : Sealed.Submissions)
			Signals.push_back(Submission.Producer);
		{
			std::lock_guard Lock(Mutex);
			for (const auto& Signal : Signals)
				require(Timeline->AssignTimelineValue(Signal));
			requiref(Timeline->CanSubmitBatch(Signals),
				"Metal queue submissions must form an ordered pending prefix.");
			for (auto& Submission : Sealed.Submissions)
			{
				auto Producer = Submission.Producer;
				auto Owners = std::make_shared<FMetalSubmissionOwners>(
					std::move(static_cast<FMetalSubmissionOwners&>(Submission)));
				TrackMetalSubmission(Sealed.State, *Submission.Command.get(), Producer, Owners);
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Metal.CommandBuffer.Commit");
					Submission.Command->commit();
				}
				requiref(Timeline->MarkSubmitted(Producer),
					"Metal queue lost an accepted GPU reservation.");
			}
		}
		Sealed.Submissions.clear();
	}

	auto CreateMetalCommandContext() -> std::unique_ptr<FMetalCommandContext>
	{ return std::make_unique<FMetalCommandContextImpl>(); }
}
