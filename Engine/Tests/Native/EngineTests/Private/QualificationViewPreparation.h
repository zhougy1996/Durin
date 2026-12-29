#pragma once

#include "../../SceneViewWarmup.h"
#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "IRendererModule.h"
#include "RHICommandList.h"

namespace Durin::Tests
{
	// The caller owns the render thread. Each preparation attempt gets its own
	// frame and admission budget before the measured draw begins.
	inline auto PrepareQualificationView(IRendererModule& Renderer, FRHICommandListImmediate& Commands,
		const FSceneViewFamily& Family, FRHITexture* Target) -> bool
	{
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			++GRenderFrameCounterRenderThread;
			Commands.GetExecutor().SubmitBeginFrame();
			Renderer.BeginFrame_RenderThread(Commands);
			const auto State = WarmupView(Renderer, Commands, Family, Target);
			Commands.GetExecutor().SubmitEndFrame();
			if (State != ERenderViewResult::RendererResourcesPending)
				return State == ERenderViewResult::Success;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		return false;
	}
}
