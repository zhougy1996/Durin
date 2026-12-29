#pragma once
#include "CoreMinimal.h"
#include "AssetDeleteModel.h"
#include "AssetTools/ProjectReferences.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/References.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Misc/FeedbackContext.h"

namespace Durin
{
	namespace AssetToolsPrivate
	{
		// Lives for one scan or one synchronous revalidation, never across a commit boundary.
		struct FDeleteReferenceScan
		{
			FDeleteReferenceScan(std::span<DObject* const> Roots, const FAssetReferencerQuery& References);
			auto References(const FPackagePath& Source, const FTopLevelAssetPath& Target) -> bool;

			const FAssetReferencerQuery& Snapshot;
			std::unordered_set<FTopLevelAssetPath> ExcludedOwners;
			std::unordered_map<FPackagePath, std::optional<std::unordered_set<FTopLevelAssetPath>>> Targets;
		};
	}

	// PreparedReferences owns the package record. Keep only its key and checked companions here.
	struct FAssetDeletionEntry
	{
		FPackagePath PackagePath;
		std::vector<std::filesystem::path> CompanionFiles;
	};

	struct FAssetDeleteModel::FImpl
	{
		EState State = EState::Waiting;
		std::vector<std::unique_ptr<FPendingDelete>> Pending;
		std::vector<DObject*> Roots;
		std::vector<const TStrongObjectPtr<DObject>*> Owners;
		struct FPartial { FWeakObjectPtr Package; std::vector<FWeakObjectPtr> Objects; bool bDirty; std::vector<std::filesystem::path> Files; };
		std::vector<FPartial> Partial;
		struct FShape { FWeakObjectPtr Package; bool bWasDirty; std::vector<DObject*> Exports; };
		std::vector<FShape> Shapes;
		std::unordered_map<std::string, FXxHash128> Bytes;
		FAssetReferencerQuery PreparedReferences;
		size_t Scanned = 0;
		std::optional<AssetToolsPrivate::FDeleteReferenceScan> ReferenceScan;
		int32 Deleted = 0;
		bool bAllowed = false, bAttempted = false, bDispatching = false;
		std::string Diagnostic;
		std::string ConfirmationWarnings;

		ASSETTOOLS_API auto PreparePackages(std::vector<FPackagePath> Paths, FFeedbackContext* Warn = nullptr) -> bool;
		ASSETTOOLS_API auto DeletePackages() -> std::optional<UnifiedError::FError>;

		auto RevalidateSelection() -> std::optional<UnifiedError::FError>;
		auto ValidatePackages(std::unordered_map<std::string, FXxHash128>& ConfirmedBytes)
			-> std::optional<UnifiedError::FError>;

		auto ScanPackages(std::vector<FPackagePath> SortedPaths, FFeedbackContext& Feedback) -> bool;

		AssetToolsPrivate::FProjectReferences Settings;
		std::vector<FAssetDeletionEntry> Entries;
		bool bPrepared = false;
		bool bExecuted = false;
		bool bBusy = false;
		struct FResident { FWeakObjectPtr Package; bool bWasDirty; std::vector<FObjectKey> Exports; };
		std::vector<FResident> Residents;
		FAssetPackageMap CompanionCandidates;
		std::unordered_map<FPackagePath, std::vector<std::filesystem::path>> OutsideCompanions;
	};
}

namespace Durin::AssetToolsPrivate
{
	// Internal construction and native-test inspection; callers execute through FAssetDeleteModel.
	struct ASSETTOOLS_API FAssetDeleteModelAccess
	{
		static auto GetImpl(FAssetDeleteModel& Model) -> FAssetDeleteModel::FImpl& { return *Model.Impl; }
	};
}
