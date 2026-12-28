#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"


namespace Durin::AssetPrivate
{
	// A failed implicit operation belongs to the calling serializer's ancestry.
	class FAssetLiveLoadGuard
	{
	public:
		FAssetLiveLoadGuard();
		~FAssetLiveLoadGuard();
		FAssetLiveLoadGuard(const FAssetLiveLoadGuard&) = delete;
		auto operator=(const FAssetLiveLoadGuard&) -> FAssetLiveLoadGuard& = delete;
		[[nodiscard]] static auto Check() -> bool;
		auto WasRejected() const -> bool { return bRejected; }
		static auto RejectionError(std::string_view Operation = {}, std::string_view Path = {}) -> UnifiedError::FError;

	private:
		static thread_local FAssetLiveLoadGuard* Current;
		FAssetLiveLoadGuard* Previous = nullptr;
		bool bRejected = false;
	};
}
