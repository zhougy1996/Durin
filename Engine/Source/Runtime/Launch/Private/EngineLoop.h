#pragma once

#include "CoreMinimal.h"
#include "LaunchArguments.h"
#include "EngineFramePhases.h"
#include "Engine/HostStartup.h"

namespace Durin
{
	// Drives process-wide engine startup, ticking, and ordered shutdown.
	class FEngineLoop
	{
	public:
		auto Init(const FEngineStartupParams& Params) -> bool;
		auto Tick() -> void;
		// The process runner calls this once, including after partial startup.
		auto Exit() -> void;
		auto QueryStartupState(bool bWaitForPresentation, std::string& OutError) const -> EHostStartupState;
		auto GetCompletedRunningTicks() const -> uint64 { return CompletedRunningTicks; }

	private:
		auto PreInit(const FEngineStartupParams& Params, std::string& ProjectAdmissionError) -> bool;
		auto GetHostFrameState() const -> FHostFrameState;
		auto TickPostEventFrame(bool bAdvanceHost) -> void;
		auto TickModalContinuation() -> void;

		// Previous tick timestamp in the platform clock's seconds domain.
		double LastTickTime = 0.0;
		uint64 CompletedRunningTicks = 0;
		bool bAllowModalContinuation = false;
	};
}
