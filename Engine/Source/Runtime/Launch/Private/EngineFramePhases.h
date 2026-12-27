#pragma once

#include "CoreMinimal.h"

#include "Misc/CoreTypes.h"

namespace Durin
{
	struct FHostFrameState
	{
		bool bStartupReady = true;
		bool bEditor = false;
		bool bMinimized = false;
		bool bFocused = true;
		int32 FrameRateLimit = 0;
		int32 BackgroundFrameRateLimit = 30;
		bool bProfilerConnected = false;
	};

	// Focus controls frame admission, not the cost allowed per admitted frame.
	// Reserve about 6 ms of a 60 Hz editor frame for UI and scene submission.
	constexpr auto GetMapChangeBudget(const FHostFrameState& State, bool bAdvanceHost) -> std::chrono::milliseconds
	{
		return std::chrono::milliseconds(State.bEditor && bAdvanceHost ? 10 : 2);
	}

	// VSync remains a separate presentation policy.
	constexpr auto GetHostFrameInterval(const FHostFrameState& State) -> double
	{
		if (State.bMinimized) return State.bEditor ? 1.0 / 5.0 : 1.0 / 20.0;
		if (!State.bStartupReady) return 1.0 / 30.0;
		const double FrameInterval = State.FrameRateLimit > 0 ? 1.0 / State.FrameRateLimit : 0.0;
		if (State.bEditor && !State.bFocused && !State.bProfilerConnected && State.BackgroundFrameRateLimit > 0)
			return std::max(FrameInterval, 1.0 / State.BackgroundFrameRateLimit);
		return FrameInterval;
	}

	// Recompute from the last admitted frame, so policy changes do not retain an old
	// deadline and input wakeups cannot reset pacing. Bound waits to observe profiler
	// connections even when no native event wakes the host.
	constexpr auto GetHostFrameWaitTimeout(const FHostFrameState& State, double LastFrameTime, double CurrentTime) -> double
	{
		return std::clamp(LastFrameTime + GetHostFrameInterval(State) - CurrentTime, 0.0, 0.05);
	}

	// Suspend admission while running a continuation to prevent nested frames.
	template <typename TRunFrame>
	auto TryRunModalContinuationFrame(
		bool& bAllowModalContinuation,
		bool bExitRequested,
		TRunFrame&& RunFrame) -> bool
	{
		if (!bAllowModalContinuation || bExitRequested)
		{
			return false;
		}
		bAllowModalContinuation = false;
		RunFrame();
		bAllowModalContinuation = true;
		return true;
	}

	// Polling and timed waiting both dispatch native events before the post-event frame.
	template <typename TPumpPlatformEvents, typename TRunFrame, typename TIsExitRequested>
	auto RunInteractiveFramePhases(
		bool& bAllowModalContinuation,
		double PlatformWaitTimeout,
		TPumpPlatformEvents&& PumpPlatformEvents,
		TRunFrame&& RunFrame,
		TIsExitRequested&& IsExitRequested) -> bool
	{
		bAllowModalContinuation = true;
		PumpPlatformEvents(PlatformWaitTimeout);
		bAllowModalContinuation = false;
		if (IsExitRequested()) return false;
		RunFrame();
		return !IsExitRequested();
	}
}
