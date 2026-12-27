#pragma once

#include "CoreMinimal.h"
#include "Asset/PackageSerialization.h"

namespace Durin
{
	// Game-thread owner. Destruction stops admission. Submitted operations have
	// their own tracked lifetimes and never call back into this object.
	class FAssetSaveBatch final
	{
	public:
		ENGINE_API explicit FAssetSaveBatch(std::span<DPackage* const> Packages,
			FAssetPackageSaveArgs Args = {});
		ENGINE_API ~FAssetSaveBatch();
		// Hooks run on GameThread. Only a known uncommitted failure may
		// be submitted again. Return true to recapture that package.
		std::function<FSavePackageResult(DPackage*)> Prepare;
		std::function<bool()> CanContinue;
		std::function<bool(const FAssetPackageOutcome&)> ShouldRetry;

		// Advances within a soft frame budget. Returns true after all outcomes are known.
		ENGINE_API auto Tick() -> bool;
		ENGINE_API auto Cancel() -> void;
		ENGINE_API auto IsCanceled() const -> bool;
		ENGINE_API auto NumPackages() const -> size_t;
		ENGINE_API auto NumCompleted() const -> size_t;
		// Consume once. A synchronous caller waits only for required save tasks.
		ENGINE_API auto Finish() -> FAssetBatchSaveResult;
	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
}
