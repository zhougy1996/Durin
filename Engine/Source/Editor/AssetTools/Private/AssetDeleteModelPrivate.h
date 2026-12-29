#pragma once
#include "CoreMinimal.h"
#include "AssetDeleteModel.h"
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
		struct FConfirmedFile
		{
			std::filesystem::path Path;
			FXxHash128 Hash;

			auto Confirm() -> std::optional<UnifiedError::FError>;
			auto IsCurrent() const -> bool;
		};
		struct FPartial
		{
			FPackagePath Path;
			// Pending owns these entries throughout the model's lifetime.
			std::vector<FPendingDelete*> Objects;
			std::vector<FConfirmedFile> Files;

			auto CaptureFiles(const FPackageData& Data) -> bool;
			auto FilesAreCurrent() const -> bool { return std::ranges::all_of(Files, &FConfirmedFile::IsCurrent); }
		};
		std::vector<FPartial> Partial;
		struct FShape
		{
			explicit FShape(DPackage* Package);
			auto Resolve(const FPackagePath& Path) const -> DPackage*;

			FWeakObjectPtr Resident;
			bool bWasDirty;
			std::vector<FObjectKey> Exports;
		};
		std::unordered_map<FPackagePath, FShape> Shapes;
		auto RefreshRoots() -> bool;
		auto ShapesMatch() const -> bool;
		static auto HasDeletionBlocker(DObject* Root) -> bool;
		FAssetReferencerQuery PreparedReferences;
		size_t Scanned = 0;
		std::optional<AssetToolsPrivate::FDeleteReferenceScan> ReferenceScan;
		int32 Deleted = 0;
		bool bAllowed = false, bAttempted = false, bBusy = false, bPrepared = false;
		std::string Diagnostic;
		std::string ConfirmationWarnings;

		ASSETTOOLS_API auto PreparePackages(std::vector<FPackagePath> Paths, FFeedbackContext* Warn = nullptr) -> bool;
		struct FRemovalResult
		{
			bool bAccepted = false;
			std::optional<UnifiedError::FError> Error;
		};
		ASSETTOOLS_API auto DeletePackages() -> FRemovalResult;
		auto DeletePartialPackages() -> void;

		auto RevalidateSelection() -> std::optional<UnifiedError::FError>;
		auto ValidatePackages(std::vector<FConfirmedFile>& Files)
			-> std::optional<UnifiedError::FError>;

		auto ScanPackages(std::vector<FPackagePath> SortedPaths, FFeedbackContext& Feedback) -> bool;

		struct FProjectWarnings
		{
			std::string ProjectFile;
			std::unordered_map<FPackagePath, std::vector<std::pair<std::string_view, FSoftObjectPath>>> ByPackage;
		};
		auto ReadProjectWarnings(const FPartial* Only = nullptr) const -> std::expected<FProjectWarnings, UnifiedError::FError>;
		auto ProjectWarningsCurrent(const FPartial* Only = nullptr) const -> bool;

		FProjectWarnings ProjectWarnings;
		std::vector<FAssetDeletionEntry> Entries;
		auto ValidateCompanionOwnership(uint64 Revision, const FPartial* Only = nullptr) const -> std::optional<UnifiedError::FError>;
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
