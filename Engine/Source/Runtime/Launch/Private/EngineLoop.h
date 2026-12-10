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

		// Returns false when mandatory process services cannot be initialized safely.
		auto PreInit(const FEngineStartupParams& Params) -> bool;
		// Returns false on failure; the process runner owns partial-startup teardown.
		auto Init() -> bool;
		auto Tick() -> void;
		// The process runner calls this once, including after partial startup.
		auto Exit() -> void;
		auto HasLoggerStarted() const -> bool { return bLoggerStarted; }
		auto WasInitializationCancelled() const -> bool
		{
			return bInitializationCancelled;
		}
		auto GetStartupState() const -> EHostStartupState;
		auto GetStartupError() const -> std::string;
		auto GetStartupCompletion(std::string& OutError) const -> EHostStartupState;
		auto GetCompletedRunningTicks() const -> uint64 { return CompletedRunningTicks; }

	private:
		auto GetHostFrameState() const -> FHostFrameState;
		auto TickPostEventFrame(bool bAdvanceHost) -> void;
		auto TickModalContinuation() -> void;

		// Previous tick timestamp in the platform clock's seconds domain.
		double LastTickTime = 0.0;
		uint64 CompletedRunningTicks = 0;
		bool bAllowModalContinuation = false;
		bool bLoggerStarted = false;
		bool bInitializationCancelled = false;
		std::string ProjectAdmissionError;
	};
}
