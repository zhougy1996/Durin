#include "IRendererModule.h"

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

	auto IRendererModule::BeginRenderingViewFamily(FSceneViewFamily Family, FViewFamilyOutput Output) -> void
	{
		CheckGameThread();
		ENQUEUE_RENDER_COMMAND(RenderViewFamily)(
			[this, Family = std::move(Family), Output = std::move(Output)](FRHICommandListImmediate& Commands) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				SubmitFamily_RenderThread(Commands, Family, Output);
			});
	}

	FSceneViewFamily::FSceneViewFamily(FSceneInterface* InScene, FSceneViewInitOptions View, FSceneViewRenderOptions InOptions, bool bPresent)
		: Scene(InScene), Options(std::move(InOptions)), bPresentOutput(bPresent)
	{
		View.ViewFamily = this;
		AddSceneView(std::move(View));
	}

	auto IRendererModule::SubmitFamily_RenderThread(FRHICommandListImmediate& Commands, const FSceneViewFamily& Family, const FViewFamilyOutput& Output) -> void
	{
		const auto Target = Output.AcquireOutput ? Output.AcquireOutput(Commands) : FTextureRHIRef{};
		FSceneViewFamilyResult Result;
		if (Target) Result = RenderViewFamily_RenderThread(Commands, Family, Target);
		if (Output.FinishOutput) Output.FinishOutput(Commands, Target, std::move(Result));
	}
}
