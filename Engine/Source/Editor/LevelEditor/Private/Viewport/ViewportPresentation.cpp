#include "Viewport/ViewportPresentation.h"

#include "Engine/EngineGlobals.h"
#include "CoreGlobals.h"
#include "Misc/Time.h"

namespace Durin::LevelEditor
{
	namespace
	{
		struct FStableEditorFrameTimingState final
		{
			uint64 StartFrame = 0;
			double StartSeconds = 0;
			FEngineFrameTiming Presented;
			float PresentedFramesPerSecond = 0.0f;
		};

		FStableEditorFrameTimingState StableEditorFrameTiming;

	} // namespace

	auto GetStableEditorFrameTiming() -> const FEngineFrameTiming&
	{
		// Count engine frames once, independently of how many windows request the snapshot.
		auto& State = StableEditorFrameTiming;
		const double Now = FTime::Seconds();
		const double Elapsed = Now - State.StartSeconds;
		if (!State.StartFrame || GFrameCounter < State.StartFrame || Elapsed >= 0.5)
		{
			State.Presented = GetEngineFrameTiming();
			State.PresentedFramesPerSecond = State.StartFrame && GFrameCounter > State.StartFrame
				? static_cast<float>((GFrameCounter - State.StartFrame) / Elapsed) : GAverageFPS;
			State.StartFrame = GFrameCounter;
			State.StartSeconds = Now;
		}
		return StableEditorFrameTiming.Presented;
	}

	auto GetStableEditorFrameTimeMilliseconds() -> float
	{
		return GetStableEditorFrameTiming().FrameIntervalMilliseconds;
	}

	auto GetStableEditorFramesPerSecond() -> float
	{
		GetStableEditorFrameTiming();
		return StableEditorFrameTiming.PresentedFramesPerSecond;
	}

} // namespace Durin::LevelEditor
