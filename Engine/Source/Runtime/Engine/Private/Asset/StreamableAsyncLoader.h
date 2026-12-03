#pragma once

#include "CoreMinimal.h"
#include "AssetAsyncLoadInternal.h"
#include "DObject/StrongObjectPtr.h"
#include "Threading/Task.h"

namespace Durin
{
	// Starts detached package reads. The GameThread consumer owns the read until its
	// inputs have been applied, keeping resident dependencies and file leases alive.
	class FStreamableAsyncLoader
	{
	public:
		class FPackageRead
		{
		public:
			FPackageRead(FPackageRead&&) = default;
			auto IsReady() const -> bool { return Task.IsCompleted(); }
			auto IsCanceled() const -> bool { return Cancellation->IsCanceled(); }
			auto Cancel() -> void;
			auto Wait() const -> void { (void)Task.Wait(); }
			auto TakeInputs() -> std::expected<FAsyncPackageInputs, UnifiedError::FError>;

		private:
			friend class FStreamableAsyncLoader;
			FPackageRead() = default;
			uint64 CatalogRevision = 0;
			std::vector<FStrongObjectPtr> ResidentDependencyPins;
			std::shared_ptr<Tasks::FCancellationToken> Cancellation = std::make_shared<Tasks::FCancellationToken>();
			Tasks::TTask<FAsyncPackageInputs> Task;
		};

		[[nodiscard]] static auto StartPackageRead(const FPackagePath& Root)
			-> std::expected<FPackageRead, UnifiedError::FError>;
	};
}
