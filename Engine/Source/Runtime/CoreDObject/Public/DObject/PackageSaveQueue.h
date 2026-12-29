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
		struct FCompleted
		{
			size_t Index;
			FSavePackageResult Result;
		};
		enum class ESubmission { Accepted, Deferred, Cancelled };
		using FSubmission = std::variant<ESubmission, FSavePackageResult>;
		using FPrepare = std::function<FSavePackageResult(FPackageSaveOptions&)>;

		COREDOBJECT_API FPackageSaveQueue();
		COREDOBJECT_API ~FPackageSaveQueue();
		COREDOBJECT_API auto NumRunning() const -> size_t;
		COREDOBJECT_API auto CanSubmit() const -> bool;
		COREDOBJECT_API auto TakeCompleted(bool bWait) -> std::optional<FCompleted>;
		// Retry a deferred index before submitting another. Preparation runs
		// once per revision. A result denotes synchronous completion or rejection.
		COREDOBJECT_API auto Submit(size_t Index, DPackage* Package, const FPrepare& Prepare,
			const std::function<bool()>& CanContinue, bool bWait) -> FSubmission;
		COREDOBJECT_API auto HasDeferred() const -> bool;
		COREDOBJECT_API auto DiscardDeferred() -> void;
	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
}
