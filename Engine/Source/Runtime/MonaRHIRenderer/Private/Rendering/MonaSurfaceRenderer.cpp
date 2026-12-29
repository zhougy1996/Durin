#include "Rendering/MonaRHIRenderingPolicy.h"
#include "Rendering/MonaOverlay.h"
#include "Rendering/ViewportPresentation.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHITransition.h"

namespace Durin::Mona
{
	static auto DrawForPresent(FRHICommandListImmediate& Cmd, FRHITexture* Back, FSurfaceResources& R,
		FSurfaceBuffers& Buffers, const FMonaSurfaceSubmission& Submission, bool bOverlay, FConsumedViewportOutputs& Outputs) -> bool
	{
		const auto Before = bOverlay ? ERHIAccess::Present : ERHIAccess::Discard;
		if (!FMonaRHIRenderingPolicy::DrawElements(Cmd, Back, R, Buffers, Submission, Before, Outputs)) return false;
		Cmd.Transition({Back, ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::Present});
		return true;
	}

	auto SubmitSurface(std::shared_ptr<FSurfaceResources> R, std::shared_ptr<FSurfaceBuffers> Buffers, FViewportRHIRef Target, FMonaSurfaceSubmission Submission) -> void
	{
		ENQUEUE_RENDER_COMMAND(MonaSurface)([R, Buffers, Target, Submission = std::move(Submission)](FRHICommandListImmediate& Cmd) {
			Cmd.SwitchPipeline(ERHIPipeline::Graphics);
			Cmd.BeginDrawingViewport(Target, nullptr);
			auto Back = GDynamicRHI->RHIGetViewportBackBuffer(Target);
			FConsumedViewportOutputs Outputs;
			if (DrawForPresent(Cmd, Back, *R, *Buffers, Submission, false, Outputs))
				EndDrawingViewportWithReceipts(Cmd, Target, true, std::move(Outputs));
			else Cmd.EndDrawingViewport(Target, false, false);
		});
	}

	FOverlayRenderer::FOverlayRenderer() : Resources(CreateSurfaceResources({})) {}
	FOverlayRenderer::~FOverlayRenderer() { Retire(); }

	auto FOverlayRenderer::Retire() -> void
	{
		if (Live) Live->store(false);
		Live.reset();
		Buffers.reset();
	}

	auto FOverlayRenderer::Prepare(FMonaSurfaceSubmission Submission) -> FOverlayDraw
	{
		if (!Resources || Submission.BatchData.Batches.empty()) return {};
		if (!Live)
		{
			Live = std::make_shared<std::atomic_bool>(true);
			Buffers = std::make_shared<FSurfaceBuffers>();
		}
		return [Valid = Live, R = Resources, Storage = Buffers, Submission = std::move(Submission)]
			(FRHICommandListImmediate& Cmd, FRHITexture* Target, FConsumedViewportOutputs& Outputs) {
			return Valid->load() && DrawForPresent(Cmd, Target, *R, *Storage, Submission, true, Outputs);
		};
	}
}
