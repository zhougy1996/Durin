#pragma once
#include "CoreMinimal.h"
#include "AssetDeleteModel.h"
#include "AssetTools/NativeAssetDeletion.h"
#include "Asset/MutationExtensions.h"
#include "AssetRegistry/References.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"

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

		ASSETTOOLS_API auto PreparePackages(const FAssetDeletionRequest&, FFeedbackContext* Warn = nullptr) -> bool;
		ASSETTOOLS_API auto ValidatePackages(std::optional<UnifiedError::FError>* OutError = nullptr) const -> bool;
		ASSETTOOLS_API auto DeletePackages(const FAssetDeletionCommit&) -> FAssetDeletionResult;

		auto ValidateFiles(const FAssetDeletionCommit& Commit, std::optional<UnifiedError::FError>* OutError) -> bool;
		auto RecordRemovedFiles() -> void;

		auto ScanPackages(std::span<const FPackagePath> Paths,
			std::span<const std::filesystem::path> Roots,
			std::optional<UnifiedError::FError>* OutError) -> bool;
		auto ValidateResidents(std::optional<UnifiedError::FError>* OutError) const -> bool;

		std::vector<const FStrongObjectPtr*> RetainedOwners;
		FAssetReferenceStoreCapture ReferenceStores;
		std::vector<FAssetDeletionEntry> Entries;
		std::vector<FAssetDeletionWarning> Warnings;
		std::vector<FAssetDeletionBlocker> Blockers;
		std::vector<std::filesystem::path> CompanionScope;
		bool bPrepared = false;
		bool bExecuted = false;
		bool bBusy = false;
		struct FResident { FWeakObjectPtr Package; bool bWasDirty; std::vector<FObjectKey> Exports; };
		std::vector<FResident> Residents;
		FAssetRegistrySnapshot PreparedSnapshot;
		FAssetDeletionFileIdentities ConfirmedBytes;
		std::unordered_set<std::string> RemovedFiles;
		std::vector<std::filesystem::path> AffectedFiles;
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
