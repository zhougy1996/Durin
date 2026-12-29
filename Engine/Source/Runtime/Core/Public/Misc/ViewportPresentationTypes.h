#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Receipts retain only this identity, never the native presentation target.
	struct FViewportPresentationIdentity final {};
	using FViewportPresentationId = std::shared_ptr<const FViewportPresentationIdentity>;

	// Selects whether a viewport must pace the frame or may skip unavailable output.
	enum class EViewportPresentationPolicy : uint8
	{
		// Uses synchronized presentation and waits for output availability.
		FramePaced,
		// Uses low-latency presentation when available and bounds output waits.
		BestEffort,
		// Prefers throughput-oriented presentation; the backend selects the native mode.
		Unsynchronized,
	};

	// Backend-neutral snapshot of the mode actually selected for a window.
	enum class EViewportPresentMode : uint8
	{
		Unavailable,
		Fifo,
		Mailbox,
		Immediate,
	};
}
