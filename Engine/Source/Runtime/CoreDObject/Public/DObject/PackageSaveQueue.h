#pragma once

#include "CoreMinimal.h"
#include "DObject/PackagePersistence.h"

namespace Durin
{
	// GameThread queue for incremental and blocking batches. The caller owns
	// selection, retries and cancellation. Accepted work outlives the queue.
	class FPackageSaveQueue
	{
	public:
		struct FCallbacks
		{
			std::function<FSavePackageResult(size_t, DPackage*, FPackageSaveOptions&)> Prepare;
			std::function<bool()> CanContinue;
			// Return true to retry an uncommitted failure with a fresh capture.
			std::function<bool(size_t, FSavePackageResult)> Complete;
		};

		COREDOBJECT_API FPackageSaveQueue();
		COREDOBJECT_API ~FPackageSaveQueue();
		COREDOBJECT_API auto Enqueue(size_t Index, DPackage& Package) -> void;
		COREDOBJECT_API auto NumOutstanding() const -> size_t;
		COREDOBJECT_API auto CancelPending() -> std::vector<size_t>;
		// One step. Returns false when idle or blocked. Callbacks are never retained.
		COREDOBJECT_API auto Advance(const FCallbacks& Callbacks, bool bWait) -> bool;
	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
}
