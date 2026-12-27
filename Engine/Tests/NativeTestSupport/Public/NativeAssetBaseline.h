#pragma once

#include "CoreMinimal.h"
#include "Profiling/Profiling.h"

namespace Durin::Testing
{
	// The optional capture handshake runs outside the measured workload.
	inline auto AwaitAssetBaselineCapture() -> bool
	{
		const char* Mode = std::getenv("DURIN_ASSET_BASELINE");
		if (!Mode || std::string_view(Mode) != "trace") return true;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (!Profiling::GetConnectionState().bConnected)
		{
			if (std::chrono::steady_clock::now() >= Deadline) return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		return true;
	}
}
