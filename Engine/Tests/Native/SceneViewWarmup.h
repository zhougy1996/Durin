#pragma once

#include "IRendererModule.h"
#include "RenderResourceCreation.h"

namespace Durin::Tests
{
	// Exercise the actual draw path without advancing the measured view's temporal history.
	inline auto WarmupView(IRendererModule& Renderer, FRHICommandListImmediate& Commands,
		const FSceneViewFamily& Source, FRHITexture* Target) -> ERenderViewResult
	{
		// Leave capture extensions, statistics and graph readbacks on the measured family.
		FSceneViewFamily Family;
		Family.Scene = Source.Scene;
		Family.Options = Source.Options;
		Family.bPresentOutput = Source.bPresentOutput;
		for (const auto& View : Source.GetViews())
		{
			AddSceneView(FSceneViewInitOptions(Family));
			auto& Copy = Family.GetViews().back();
			Copy = View;
			Copy.ViewStateId = {};
		}
		FRenderResourceAttemptState Attempt;
		FRenderPipelinePreparationScope Resources(Attempt, {});
		const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result;
		if (Resources.HasPending() && Result != ERenderViewResult::InvalidOutput)
			return ERenderViewResult::RendererResourcesPending;
		return Result;
	}
}
