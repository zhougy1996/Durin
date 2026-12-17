#pragma once

#include "CoreMinimal.h"
#include "LaunchArguments.h"
#include "EngineFramePhases.h"

namespace Durin
{
	// Drives process-wide engine startup, ticking, and ordered shutdown.
	class FEngineLoop
	{
	public:
		auto PreInit(const FEngineStartupParams& Params) -> bool;
		auto Init() -> bool;
		// True only when this invocation advanced the running host.
		auto Tick() -> bool;
		// The process runner calls this once, including after partial startup.
		auto Exit() -> void;

	private:
		auto GetHostFrameState() const -> FHostFrameState;
		auto TickPostEventFrame(bool bAdvanceHost) -> bool;
		auto TickModalContinuation() -> void;

		std::string ProjectAdmissionError;
		// Previous tick timestamp in the platform clock's seconds domain.
		double LastTickTime = 0.0;
		bool bAllowModalContinuation = false;
	};
}
