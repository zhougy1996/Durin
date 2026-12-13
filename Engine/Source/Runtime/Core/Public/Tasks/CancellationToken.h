#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"
#include "HAL/Platform.h"
#include "CoreAPI.h"

namespace Durin::Tasks
{
	// Cooperative cancellation; callers own the token lifetime and capture it explicitly.
	class FCancellationToken
	{
	public:
		FCancellationToken() = default;
		FCancellationToken(const FCancellationToken&) = delete;
		auto operator=(const FCancellationToken&) -> FCancellationToken& = delete;
		auto Cancel() -> void { bCanceled.store(true, std::memory_order_relaxed); }
		auto IsCanceled() const -> bool { return bCanceled.load(std::memory_order_relaxed); }
	private:
		std::atomic<bool> bCanceled = false;
	};

	// Borrows a token on this thread. Nested scopes may pass the same token or nullptr.
	class FCancellationTokenScope
	{
	public:
		CORE_API FCancellationTokenScope(FCancellationToken& Token);
		CORE_API FCancellationTokenScope(FCancellationToken* Token);
		CORE_API ~FCancellationTokenScope();
		FCancellationTokenScope(const FCancellationTokenScope&) = delete;
		auto operator=(const FCancellationTokenScope&) -> FCancellationTokenScope& = delete;

		CORE_API static auto GetCurrentCancellationToken() -> FCancellationToken*;
		static auto IsCurrentWorkCanceled() -> bool
		{
			const auto* Token = GetCurrentCancellationToken();
			return Token && Token->IsCanceled();
		}

	private:
		bool bHasActiveScope = false;
	};
}
