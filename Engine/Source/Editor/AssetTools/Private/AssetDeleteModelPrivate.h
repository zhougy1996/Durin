#pragma once
#include "CoreMinimal.h"
#include "AssetDeleteModel.h"
#include "Asset/MutationExtensions.h"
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
			explicit FDeleteReferenceScan(std::span<DObject* const> Roots);
			auto References(const FPackagePath& Source, const FTopLevelAssetPath& Target) -> bool;

			FAssetRegistrySnapshot Snapshot = CaptureAssetRegistrySnapshot();
			std::unordered_set<FTopLevelAssetPath> ExcludedOwners;
			std::unordered_map<FPackagePath, std::optional<std::unordered_set<FTopLevelAssetPath>>> Targets;
		};
	}

	// Owns the expected catalog metadata and companion closure of one selected package.
	struct FAssetDeletionEntry
	{
		FPackageData RegistryEntry;
		std::vector<std::filesystem::path> CompanionFiles;
	};

	struct FAssetDeleteModel::FImpl
	{
		EState State = EState::Waiting;
		std::vector<std::unique_ptr<FPendingDelete>> Pending;
		std::vector<DObject*> Roots;
		std::vector<const FStrongObjectPtr*> Owners;
		struct FPartial { FWeakObjectPtr Package; std::vector<FWeakObjectPtr> Objects; bool bDirty; std::vector<std::filesystem::path> Files; };
		std::vector<FPartial> Partial;
		struct FShape { FWeakObjectPtr Package; bool bWasDirty; std::vector<DObject*> Exports; };
		std::vector<FShape> Shapes;
		std::unordered_map<std::string, FXxHash128> Bytes;
		FAssetReferenceStoreCapture Stores;
		uint64 RegistryRevision = 0;
		size_t Scanned = 0;
		std::optional<AssetToolsPrivate::FDeleteReferenceScan> ReferenceScan;
		int32 Deleted = 0;
		bool bAllowed = false, bAttempted = false, bDispatching = false;
		std::string Diagnostic;
		std::string ConfirmationWarnings;

		ASSETTOOLS_API auto PreparePackages(std::vector<FPackagePath> Paths, FFeedbackContext* Warn = nullptr) -> bool;
		ASSETTOOLS_API auto DeletePackages() -> std::optional<UnifiedError::FError>;

		static auto SafeFile(const std::filesystem::path& Path) -> bool;
		auto ValidatePackages(std::unordered_map<std::string, FXxHash128>& ConfirmedBytes) const
			-> std::optional<UnifiedError::FError>;

		auto ScanPackages(std::vector<FPackagePath> SortedPaths, FFeedbackContext& Feedback) -> bool;

		FAssetReferenceStoreCapture ReferenceStores;
		std::vector<FAssetDeletionEntry> Entries;
		std::vector<std::filesystem::path> CompanionScope;
		bool bPrepared = false;
		bool bExecuted = false;
		bool bBusy = false;
		struct FResident { FWeakObjectPtr Package; bool bWasDirty; std::vector<FObjectKey> Exports; };
		std::vector<FResident> Residents;
		FAssetCatalogSnapshot PreparedCatalog;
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
