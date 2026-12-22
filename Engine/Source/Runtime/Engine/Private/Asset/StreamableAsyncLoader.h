#pragma once

#include "CoreMinimal.h"
#include "AssetAsyncLoadInternal.h"
#include "DObject/StrongObjectPtr.h"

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
			auto IsReady() const -> bool;
			auto IsCanceled() const -> bool;
			auto Cancel() -> void;
			auto Wait() const -> void;
			auto TakeInputs() -> std::expected<FAsyncPackageInputs, UnifiedError::FError>;

		private:
			friend class FStreamableAsyncLoader;
			FPackageRead() = default;
			uint64 CatalogRevision = 0;
			std::vector<TStrongObjectPtr<DObject>> ResidentDependencyPins;
			struct FReadState;
			std::shared_ptr<FReadState> State;
		};

		[[nodiscard]] static auto StartPackageRead(const FPackagePath& Root)
			-> std::expected<FPackageRead, UnifiedError::FError>;
	};
}
