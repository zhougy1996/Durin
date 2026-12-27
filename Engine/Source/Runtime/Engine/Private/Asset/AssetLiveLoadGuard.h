#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"


namespace Durin::AssetPrivate
{
	// A rejection on any thread invalidates all enclosing guarded loads,
	// even when a callback ignores the immediate failure.
	class FAssetLiveLoadGuard
	{
	public:
		explicit FAssetLiveLoadGuard(bool bEnabled, bool bWorker = false);
		~FAssetLiveLoadGuard();
		FAssetLiveLoadGuard(const FAssetLiveLoadGuard&) = delete;
		auto operator=(const FAssetLiveLoadGuard&) -> FAssetLiveLoadGuard& = delete;
		[[nodiscard]] static auto Check() -> bool;
		auto WasRejected() const -> bool;
		static auto RejectionError(std::string_view Operation = {}, std::string_view Path = {}) -> UnifiedError::FError;

	private:
		static thread_local FAssetLiveLoadGuard* WorkerGuard;
		FAssetLiveLoadGuard* Previous = nullptr;
		bool bWorker = false;
		bool bRejected = false;
		static std::atomic_uint64_t ActiveCount;
		static std::atomic_uint64_t Rejections;
		uint64 InitialRejections = 0;
		bool bEnabled = false;
	};
}
