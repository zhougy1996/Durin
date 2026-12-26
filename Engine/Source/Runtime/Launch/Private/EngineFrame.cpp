#include "EngineFrame.h"
#include "IRendererModule.h"

#include "Engine/Engine.h"
#include "Engine/EngineGlobals.h"
#include "Misc/Time.h"
#include "Mona.h"
#include "Profiling/Profiling.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
		auto BeginFrameRenderThread(
			FRHICommandListImmediate& CommandList,
			uint64 LogicFrameCounter,
			uint64 RenderFrameCounter) -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RenderFrame.Begin");
			check(IsInRenderingThread());
			GFrameCounterRenderThread = LogicFrameCounter;
			GRenderFrameCounterRenderThread = RenderFrameCounter;
			CommandList.SwitchPipeline(ERHIPipeline::Graphics);
			CommandList.GetExecutor().SubmitBeginFrame();
		}

		auto EndFrameRenderThread(
			FRHICommandListImmediate& RHICmdList,
			uint64 LogicFrameCounter,
			uint64 RenderFrameCounter) -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RenderFrame.End");
			check(IsInRenderingThread());
			check(GFrameCounterRenderThread == LogicFrameCounter);
			check(GRenderFrameCounterRenderThread == RenderFrameCounter);
			RHICmdList.GetExecutor().SubmitEndFrame();
		}
	}

	namespace
	{
		auto RenderFrame() -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.RenderFrame");
			if (GDynamicRHI == nullptr)
			{
				RecordEngineFrameRenderTimings(0.0f, 0.0f, 0.0f, 0.0f);
				return;
			}

			const uint64 LogicFrameCounter = GFrameCounter;
			const uint64 RenderFrameCounter = GRenderFrameCounter;
			auto* Renderer = GEngine ? GEngine->GetRendererModule() : nullptr;
			ENQUEUE_RENDER_COMMAND(BeginFrame)(
				[LogicFrameCounter, RenderFrameCounter, Renderer](FRHICommandListImmediate& CommandList) {
					BeginFrameRenderThread(CommandList, LogicFrameCounter, RenderFrameCounter);
					if (Renderer) Renderer->BeginFrame_RenderThread(CommandList);
				});

			const double UIFrameBuildStarted = FTime::Seconds();
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.UIFrameBuild");
				Mona::NewFrame();
				// Immediate windows process viewport input and refresh retained models.
				// Snapshot those edits in the same frame, still before scene submission.
				if (Mona::GetActiveUIBackend() != nullptr)
					Mona::FMonaApplication::Get().DrawWindows();
				if (Mona::FMonaApplication::IsInitialized()) Mona::FMonaApplication::Get().PrepareSurfaces();
			}
			const double SceneSubmissionStarted = FTime::Seconds();
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.SceneSubmission");
				if (GEngine)
					GEngine->RedrawViewports();
			}
			const double UISubmissionStarted = FTime::Seconds();
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.UISubmission");
				Mona::Render();
				if (Mona::FMonaApplication::IsInitialized()) Mona::FMonaApplication::Get().SubmitSurfaces();
			}
			const double UISubmissionEnded = FTime::Seconds();

			ENQUEUE_RENDER_COMMAND(EndFrame)(
				[LogicFrameCounter, RenderFrameCounter](FRHICommandListImmediate& RHICmdList) {
					EndFrameRenderThread(RHICmdList, LogicFrameCounter, RenderFrameCounter);
				});
			const double SyncStarted = FTime::Seconds();
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("EngineLoop.RenderSyncWait");
				FFrameSync::Sync(FFrameSync::EFlushMode::EndFrame);
			}
			RecordEngineFrameRenderTimings(
				static_cast<float>((SceneSubmissionStarted - UIFrameBuildStarted) * 1000.0),
				static_cast<float>((UISubmissionStarted - SceneSubmissionStarted) * 1000.0),
				static_cast<float>((UISubmissionEnded - UISubmissionStarted) * 1000.0),
				static_cast<float>((FTime::Seconds() - SyncStarted) * 1000.0));
			GRenderFrameCounter++;
		}
	}

	auto RenderEngineFrame() -> void
	{
		RenderFrame();
	}
}
