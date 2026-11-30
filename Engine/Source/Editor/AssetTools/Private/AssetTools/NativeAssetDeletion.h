#pragma once

#include "CoreMinimal.h"

#include "Asset/AssetWriteErrors.h"
#include "Asset/MutationExtensions.h"
#include "AssetRegistry/References.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"

#include "AssetToolsAPI.h"
#include "Misc/FeedbackContext.h"
#include "DObject/StrongObjectPtr.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/PackageInspection.h"

namespace Durin
{
	class DClass;
	class FStrongObjectPtr;
}

namespace Durin
{
	// Editor acceptance failures that prevent a confirmed selection from being deleted.
	enum class EAssetDeletionBlocker : uint8
	{
		MissingAsset,
		ExternalPersistentReference,
		ExternalLoadedReference,
		RedirectorTargetNotSelected,
		TargetRedirectorsNotSelected,
		LoadingPackage,
		DirtyPackage,
		ReferenceStoreInspectionFailed,
		CompanionInspectionFailed,
		CompanionOwnershipConflict,
		ExternalCompanionOwner,
	};

	// Identifies the selected asset and the conflicting reference or physical participant.
	struct FAssetDeletionBlocker
	{
		EAssetDeletionBlocker Kind = EAssetDeletionBlocker::MissingAsset;
		FPackagePath AssetPath;
		FPackagePath RelatedAssetPath;
		std::filesystem::path PhysicalPath;
		std::string Details;
	};

	// Exact warning facts retained for confirmation and stale-operation revalidation.
	struct FAssetDeletionWarning
	{
		FPackagePath AssetPath;
		std::vector<FPackagePath> RedirectorPaths;
		std::vector<FPackagePath> SoftReferencerPaths;
		std::vector<std::string> ExternalOccurrences;
		std::string Details;

		auto operator==(const FAssetDeletionWarning&) const -> bool = default;
	};

	// Owns the expected catalog metadata and companion closure of one selected package.
	struct FAssetDeletionEntry
	{
		FPackageData RegistryEntry;
		std::vector<std::filesystem::path> CompanionFiles;
		bool bLoaded = false;
	};

	// Keys are normalized absolute generic paths; values identify complete file bytes.
	using FAssetDeletionFileIdentities = std::unordered_map<std::string, FXxHash128>;

	struct FAssetDeletionResult
	{
		std::optional<UnifiedError::FError> Error;
		bool bRegistryUpdatePending = false;
		explicit operator bool() const { return !Error; }
	};

	// Record paths removed or left unverifiable by destructive I/O, including on failure.
	struct FAssetDeletionCommit
	{
		std::function<std::expected<void, UnifiedError::FError>(std::vector<std::filesystem::path>&)> Delete;
		// Optional host validation of its complete immutable physical selection. Called
		// once per attempt after asset policy validation, before residency release.
		// It must freshly hash confirmed files and reject changes,
		// and return verified identities for every surviving package and companion.
		// AssetTools uses these identities for admission; absent callbacks use its
		// own hashing. Returning only cached identities does not satisfy this contract.
		// False rejects the attempt; a supplied diagnostic is optional.
		std::function<bool(FAssetDeletionFileIdentities&, std::optional<UnifiedError::FError>*)> ValidateFiles;
	};

	// Includes physical roots so companion ownership can be checked for mixed selections.
	struct FAssetDeletionRequest
	{
		std::vector<FPackagePath> AssetPaths;
		std::vector<std::filesystem::path> PhysicalRoots;
		std::vector<const FStrongObjectPtr*> RetainedOwners;
	};

}
