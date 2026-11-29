#include "IRendererModule.h"

#include "RDG/RDGDiagnostics.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto AddSceneView(FSceneViewInitOptions InitOptions) -> void
	{
		checkf(InitOptions.ViewFamily, "AddSceneView requires a destination view family");
		InitOptions.ViewFamily->Views.emplace_back(std::move(InitOptions));
	}

	auto IRendererModule::BeginRenderingViewFamily(FSceneViewFamily Family) -> void
	{
		CheckGameThread();
		ENQUEUE_RENDER_COMMAND(RenderViewFamily)(
			[this, Family = std::move(Family)](FRHICommandListImmediate& Commands) mutable {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				SubmitFamily_RenderThread(Commands, Family);
			});
	}

	FSceneViewFamily::FSceneViewFamily(const FSceneViewRenderRequest& Request)
		: Scene(Request.Scene), Options(Request.Options), bPresentOutput(Request.bPresentOutput),
		  GetViewPreparation(Request.GetViewPreparation)
	{
		auto InitOptions = Request.ViewInitOptions;
		InitOptions.ViewFamily = this;
		AddSceneView(std::move(InitOptions));
	}

	auto IRendererModule::PrepareViewResources(FRHICommandListImmediate& Commands, const FSceneViewRenderRequest& Request,
		const FRenderResourcePreparation& Preparation) -> FRenderResourcePreparationProgress
	{
		if (!Preparation.NeedsPreparation()) return Preparation.GetProgress();
		return PrepareViewFamilyResources(Commands, FSceneViewFamily(Request), Request.OutputTarget, Preparation);
	}

	auto IRendererModule::RenderView(FRHICommandListImmediate& Commands, const FSceneViewRenderRequest& Request) -> ERenderViewResult
	{
		FSceneViewFamily Family(Request);
		Family.bCollectStatistics = Request.Statistics != nullptr;
		Family.bCaptureGraph = Request.Capture != nullptr;
		Family.AcquireOutput = [&](FRHICommandListImmediate&) { return FTextureRHIRef(Request.OutputTarget); };
		ERenderViewResult Result = ERenderViewResult::InvalidOutput;
		Family.FinishOutput = [&](FRHICommandListImmediate&, FRHITexture*, FSceneViewFamilyResult Outcome) {
			Result = Outcome.Result;
			if (Request.Statistics)
				*Request.Statistics = Outcome.Statistics.empty() ? FSceneViewStatistics{} : std::move(Outcome.Statistics.front());
			if (Request.Capture)
				*Request.Capture = Outcome.Captures.empty() ? FRDGCapture{} : std::move(*Outcome.Captures.front());
		};
		SubmitFamily_RenderThread(Commands, Family);
		return Result;
	}

	auto IRendererModule::SubmitFamily_RenderThread(FRHICommandListImmediate& Commands, FSceneViewFamily& Family) -> void
	{
		const auto Target = Family.AcquireOutput ? Family.AcquireOutput(Commands) : FTextureRHIRef{};
		FSceneViewFamilyResult Result;
		if (Target) Result = RenderViewFamily_RenderThread(Commands, Family, *Target);
		if (Family.FinishOutput) Family.FinishOutput(Commands, Target, std::move(Result));
	}
}
