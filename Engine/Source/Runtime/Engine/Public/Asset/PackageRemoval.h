#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"

#include "Misc/UnifiedError.h"
#include "Delegates/Delegate.h"
#include "AssetRegistry/Catalog.h"
#include "EngineAPI.h"

namespace Durin
{
	class DPackage;
	// Broadcast on the game thread for each resident package admitted for deletion.
	ENGINE_API auto OnPackageDeleted() -> TMulticastDelegate<void(DPackage&)>&;

	// Read-only admission check for open levels, roots, native owners and external
	// live GC references. References within the complete removal set are allowed.
	ENGINE_API auto ValidatePackageRemovalReferences(std::span<const FPackagePath> Packages,
		FPackagePath* OutBlockedPackage = nullptr,
		std::span<const TStrongObjectPtr<DObject>* const> ExcludedOwners = {}) -> std::expected<void, UnifiedError::FError>;

	// Paths selects the removal set. Expected may also contain unselected
	// referencers. Both are borrowed for the duration of each synchronous call.
	// Validates the entire expected set before retiring its resident object graphs.
	// Rejects cooked mode, stale metadata, loading/dirty packages and outside hard
	// referencers. References within the set are allowed. Main-thread authoring only.
	ENGINE_API auto ReleasePackagesForRemoval(
		std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision,
			std::span<const TStrongObjectPtr<DObject>* const> ExcludedOwners = {}, bool bAllowDirty = false) -> std::expected<void, UnifiedError::FError>;

	// Removes only matching catalog entries after their package files are absent.
	// Failure leaves catalog publication unchanged; callers fence paths after an I/O commit.
	ENGINE_API auto PublishPackageRemoval(
		std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>;
}
