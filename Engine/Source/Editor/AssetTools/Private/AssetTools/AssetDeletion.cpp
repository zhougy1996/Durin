#include "Asset/RegistryOperations.h"
#include "Asset/AssetWriteErrors.h"
#include "AssetDeletionInternal.h"
#include "AssetDeleteModelPrivate.h"
#include "Asset/Load.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "DObject/Class.h"
#include "Asset/PackageRemoval.h"
#include "AssetRegistry/Publication.h"
#include "DObject/Package.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/FileHelper.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	auto FAssetDeleteModel::FImpl::DeletePackages() -> std::optional<UnifiedError::FError>
	{
		if (!bPrepared || bExecuted || bBusy)
			return UnifiedError::FError{AssetWriteErrors::StaleData,
				"Only a prepared asset deletion job can execute."};
		TGuardValue Busy(bBusy, true);
		std::unordered_map<std::string, FXxHash128> ConfirmedBytes;
		if (auto Error = ValidatePackages(ConfirmedBytes)) return Error;

		// Release checks the revision, package identities, loading state and live
		// references for the entire confirmed selection before retiring any graph.
		std::vector<FPackageData> Packages;
		Packages.reserve(Entries.size());
		for (const auto& Entry : Entries) Packages.push_back(Entry.RegistryEntry);
		if (auto Released = ReleasePackagesForRemoval(Packages, PreparedCatalog.Revision, Owners, true); !Released)
			return std::move(Released.error());
		bExecuted = true;
		bool bRemovedAny = false;
		std::optional<UnifiedError::FError> DeleteError;
		for (const auto& Entry : Entries)
		{
			std::vector<std::filesystem::path> Files{Entry.RegistryEntry.PhysicalPath};
			Files.insert(Files.end(), Entry.CompanionFiles.begin(), Entry.CompanionFiles.end());
			for (const auto& File : Files)
			{
				const auto Expected = ConfirmedBytes.find(std::filesystem::absolute(File).lexically_normal().generic_string());
				const auto Actual = FFileHelper::HashFileXx128(File);
				if (!AssetToolsPrivate::CanDeleteFile(File) || !Actual || Expected == ConfirmedBytes.end() || *Actual != Expected->second)
				{
					DeleteError.emplace(AssetWriteErrors::StaleData, "Deletion file changed immediately before destruction.");
					break;
				}
				std::error_code Error;
				if (!std::filesystem::remove(File, Error) || Error)
				{
					DeleteError.emplace(AssetWriteErrors::IoError, "Could not remove " + File.generic_string());
					break;
				}
				bRemovedAny = true;
			}
			if (DeleteError) break;
		}

		// A removed file can reappear, and a failed removal can race another writer.
		size_t MissingFileCount = 0;
		for (const auto& [File, Hash] : ConfirmedBytes)
		{
			std::error_code Error;
			const auto Status = std::filesystem::symlink_status(File, Error);
			if ((!Error || Error == std::errc::no_such_file_or_directory)
				&& Status.type() == std::filesystem::file_type::not_found) ++MissingFileCount;
		}
		if (DeleteError)
		{
			DeleteError->PushContext("operation", "AssetDeletionFailed: deletion attempt failed; prepare a new operation before retrying.");
		}
		else if (!Packages.empty())
		{
			auto Published = PublishPackageRemoval(Packages, PreparedCatalog.Revision);
			if (Published) return {};
			DeleteError = std::move(Published.error());
			const bool bRegistryUpdatePending = !DeleteError->Is({"File", "IoError"}) && MissingFileCount == ConfirmedBytes.size();
			DeleteError->PushContext("operation", bRegistryUpdatePending
				? "Destructive deletion committed; Registry reconcile is required."
				: "Deletion could not publish catalog removal; prepare a new operation before retrying.");
		}
		if (bRemovedAny || MissingFileCount != 0)
		{
			std::vector<FPackagePath> Paths;
			Paths.reserve(Packages.size());
			for (const auto& Package : Packages) Paths.push_back(Package.PackagePath);
			FenceAssetRegistryProjection(Paths);
		}
		return DeleteError;
	}

	auto FAssetDeleteModel::FImpl::ScanPackages(std::vector<FPackagePath> SortedPaths, FFeedbackContext& Feedback) -> bool
	{
		if (GetAssetRuntimeConfiguration().IsCooked())
		{
			Feedback.Error(UnifiedError::FError{AssetWriteErrors::ReadOnlyMode,
				"Cooked runtime package mode does not permit asset deletion."}.ToString());
			return false;
		}

		std::ranges::sort(
			SortedPaths,
			[](const FPackagePath& A, const FPackagePath& B) {
				return A.GetView() < B.GetView();
			});
		SortedPaths.erase(
			std::unique(SortedPaths.begin(), SortedPaths.end()),
			SortedPaths.end());
		const std::unordered_set<FPackagePath> DeletionSet(
			SortedPaths.begin(), SortedPaths.end());
		// Interactive scans already own a snapshot. A changed revision invalidates the whole analysis.
		if (ReferenceScan && ReferenceScan->Snapshot.Revision != GetAssetCatalogRevision())
		{
			Feedback.Error("Asset registry changed during deletion analysis.");
			return false;
		}
		auto Snapshot = ReferenceScan ? std::move(ReferenceScan->Snapshot) : CaptureAssetRegistrySnapshot();
		PreparedCatalog = std::move(Snapshot.Catalog);

		std::vector<std::string> Errors;
		for (const FPackagePath& Path : SortedPaths)
		{
			const auto* Data = PreparedCatalog.FindExact(Path);
			if (!Path.IsValid() || !Data)
			{
				Errors.push_back(std::format("Asset {} was not found.", Path.ToString()));
				continue;
			}

			if (auto* Loaded = FindResidentPackage(Path))
			{
				FResident Resident{FWeakObjectPtr(Loaded), Loaded->IsDirty()};
				for (auto* Export : Loaded->GetTopLevelAssets()) Resident.Exports.emplace_back(Export);
				Residents.push_back(std::move(Resident));
			}
			FAssetDeletionEntry Entry{.RegistryEntry = *Data};
			if (IsPackageLoading(Path))
				Errors.push_back(std::format("Asset {} is currently loading.", Path.ToString()));
			if (auto Error = AssetToolsPrivate::InspectAssetCompanionFiles(*Data, Entry.CompanionFiles))
				Errors.push_back(std::format("Asset {} failed companion inspection. {}", Path.ToString(), Error->ToString()));
			Entries.push_back(std::move(Entry));
		}
		FPackagePath BlockedPackage;
		if (const auto References = ValidatePackageRemovalReferences(SortedPaths, &BlockedPackage, Owners); !References)
			Errors.push_back(std::format("Asset {} cannot be deleted. {}", BlockedPackage.ToString(), References.error().ToString()));
		for (const auto& Entry : Entries)
			CompanionScope.insert(CompanionScope.end(), Entry.CompanionFiles.begin(), Entry.CompanionFiles.end());

		if (auto Result = Settings.Read(); !Result) Errors.push_back(Result.error().ToString());

		const auto& ReferenceIndex = Snapshot.References;
		std::vector<std::string> Warnings;
		for (const auto& Path : SortedPaths)
		{
			std::unordered_set<FPackagePath> SoftReferencers;
			for (const auto& Edge : ReferenceIndex.FindReferencers(Path))
			{
				if (DeletionSet.contains(Edge.SourcePackage)) continue;
				if (Edge.Kind == EAssetReferenceKind::SoftObject)
				{
					SoftReferencers.insert(Edge.SourcePackage);
					continue;
				}
				const auto* Other = PreparedCatalog.FindExact(Edge.SourcePackage);
				// Redirect hard blockers have dedicated actionable closure diagnostics.
				if (!Other || (!Other->TopLevelAssets.empty() && std::ranges::all_of(Other->TopLevelAssets, &FAssetData::IsRedirector))) continue;
				Errors.push_back(std::format("Asset {} is referenced by {}.", Path.ToString(), Edge.SourcePackage.ToString()));
			}
			if (!SoftReferencers.empty())
				Warnings.push_back(std::format(
					"Deleting {} leaves {} package(s) with dangling soft references. Review the referencers before confirming.",
					Path.ToString(), SoftReferencers.size()));
			if (Path == SortedPaths.front() && !ReferenceIndex.IsComplete())
				Warnings.push_back(std::format(
					"The package reference index is incomplete ({} error{}), so soft-reference warning counts may be incomplete.",
					ReferenceIndex.GetErrors().size(), ReferenceIndex.GetErrors().size() == 1 ? "" : "s"));
		}

		std::unordered_map<std::string, std::vector<FPackagePath>> CompanionOwners;
		for (const auto& Entry : Entries)
			for (const auto& File : Entry.CompanionFiles)
				CompanionOwners[File.generic_string()].push_back(Entry.RegistryEntry.PackagePath);
		if (!CompanionScope.empty())
		{
			for (const auto& [OwnerPath, OwnerData] : PreparedCatalog.Assets)
			{
				if (DeletionSet.contains(OwnerPath)) continue;
				if (!AssetToolsPrivate::MayOwnCompanionInRoots(OwnerData, CompanionScope)) continue;
				std::vector<std::filesystem::path> Files;
				if (AssetToolsPrivate::InspectAssetCompanionFiles(OwnerData, Files)) continue;
				for (const std::filesystem::path& File : Files)
					CompanionOwners[File.generic_string()].push_back(OwnerPath);
				OutsideCompanions.emplace(OwnerPath, std::move(Files));
			}
		}
		for (const FAssetDeletionEntry& Entry : Entries)
		{
			for (const std::filesystem::path& File : Entry.CompanionFiles)
			{
				auto& FileOwners = CompanionOwners.at(File.generic_string());
				std::ranges::sort(
					FileOwners,
					[](const FPackagePath& A, const FPackagePath& B) {
						return A.GetView() < B.GetView();
					});
				FileOwners.erase(std::unique(FileOwners.begin(), FileOwners.end()), FileOwners.end());
				if (FileOwners.size() > 1)
					Errors.push_back(std::format("Asset {} shares companion file {} with multiple assets.",
						Entry.RegistryEntry.PackagePath.ToString(), File.generic_string()));
				for (const FPackagePath& Owner : FileOwners)
					if (!DeletionSet.contains(Owner))
						Errors.push_back(std::format("Asset {} has companion file {} owned by {} outside the deletion set.",
							Entry.RegistryEntry.PackagePath.ToString(), File.generic_string(), Owner.ToString()));
			}
		}

		std::ranges::sort(Errors);
		for (const auto& Error : Errors) Feedback.Error(Error);

		auto AppendSettingsWarnings = [&](const FPackagePath& Path, const FPartial* Selection) {
			std::vector<std::string_view> Keys;
			auto Check = [&](std::string_view Key, FSoftObjectPath Target) {
				if (Target.GetPackagePath() != Path) return;
				if (Selection)
				{
					if (Target.IsPackage() && !ResolveLevelPackage(Path, Target)) return;
					if (std::ranges::none_of(Selection->Objects, [&](const auto& Weak) {
						auto* Object = Weak.Get();
						return Object && Object->GetObjectPath() == Target.ToString();
					})) return;
				}
				Keys.push_back(Key);
			};
			Check("Editor.StartupMap", FSoftObjectPath(Settings.StartupMap));
			Check("Game.DefaultData", Settings.DefaultData);
			Check("Game.DefaultLevel", FSoftObjectPath(Settings.DefaultLevel));
			if (Keys.empty()) return;
			std::string Names;
			for (auto Key : Keys) { if (!Names.empty()) Names += ", "; Names += Key; }
			Warnings.push_back(std::format("Deleting {} leaves {} dangling project setting(s) ({}). Update those settings before confirming.",
				Path.ToString(), Keys.size(), Names));
		};
		for (const auto& Path : SortedPaths) AppendSettingsWarnings(Path, nullptr);
		for (const auto& Selection : Partial)
			if (auto* Package = Cast<DPackage>(Selection.Package.Get()))
				AppendSettingsWarnings(Package->GetPackagePathIdentity(), &Selection);
		std::ranges::sort(Warnings);
		for (const auto& Warning : Warnings)
		{
			ConfirmationWarnings += '\n';
			ConfirmationWarnings += Warning;
			Feedback.Warning(Warning);
		}
		return Errors.empty();
	}

	auto FAssetDeleteModel::FImpl::ValidatePackages(
		std::unordered_map<std::string, FXxHash128>& ConfirmedBytes) const -> std::optional<UnifiedError::FError>
	{
		if (GetAssetRuntimeConfiguration().IsCooked())
			return UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cooked content cannot be deleted."};
		// Catalog publications include reference facts. An unchanged revision keeps
		// the confirmed alias closure and warnings valid; files and settings have
		// independent lifetimes and must still be checked below.
		if (GetAssetCatalogRevision() != PreparedCatalog.Revision)
			return UnifiedError::FError{AssetWriteErrors::StaleData, "The asset Registry changed after deletion confirmation."};
		for (const auto& Entry : Entries)
		{
			std::vector<std::filesystem::path> Files;
			if (auto Error = AssetToolsPrivate::InspectAssetCompanionFiles(Entry.RegistryEntry, Files)) return Error;
			if (Files != Entry.CompanionFiles)
				return UnifiedError::FError{AssetWriteErrors::StaleData, "Selected companion files changed after confirmation."};
		}
		std::unordered_map<FPackagePath, std::vector<std::filesystem::path>> Companions;
		if (!CompanionScope.empty())
		{
			for (const auto& [Path, Data] : PreparedCatalog.Assets)
			{
				if (std::ranges::any_of(Entries, [&](const auto& Entry) {
					return Entry.RegistryEntry.PackagePath == Path;
				})) continue;
				if (!AssetToolsPrivate::MayOwnCompanionInRoots(Data, CompanionScope)) continue;
				std::vector<std::filesystem::path> Files;
				if (AssetToolsPrivate::InspectAssetCompanionFiles(Data, Files)) continue;
				Companions.emplace(Path, std::move(Files));
			}
		}
		if (Companions != OutsideCompanions)
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Companion ownership changed after confirmation."};

		for (const auto& Entry : Entries)
		{
			std::vector<std::filesystem::path> Files = Entry.CompanionFiles;
			Files.push_back(Entry.RegistryEntry.PhysicalPath);
			for (const auto& File : Files)
			{
				const auto Key = std::filesystem::absolute(File).lexically_normal().generic_string();
				if (ConfirmedBytes.contains(Key)) continue;
				const auto Hashed = FFileHelper::HashFileXx128(File);
				if (!Hashed) return ToError(Hashed.error());
				ConfirmedBytes.emplace(Key, *Hashed);
			}
		}

		if (!Settings.IsCurrent())
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Project.yaml changed after confirmation."};
		for (const auto& Resident : Residents)
		{
			auto* Package = Cast<DPackage>(Resident.Package.Get());
			std::vector<FObjectKey> Exports;
			if (Package) for (auto* Export : Package->GetTopLevelAssets()) Exports.emplace_back(Export);
			if (!Package || Package->IsDirty() != Resident.bWasDirty || Exports != Resident.Exports)
				return UnifiedError::FError{AssetWriteErrors::StaleData, "The live deletion selection or its unsaved changes changed after confirmation."};
		}
		return {};
	}

	auto FAssetDeleteModel::FImpl::PreparePackages(std::vector<FPackagePath> Paths, FFeedbackContext* Warn) -> bool
	{
		if (bBusy) return false;
		bPrepared = false;
		bExecuted = false;
		Entries.clear();
		ConfirmationWarnings.clear();
		CompanionScope.clear();
		Residents.clear();
		PreparedCatalog = {};
		Settings = {};
		OutsideCompanions.clear();
		TGuardValue Busy(bBusy, true);
		bPrepared = ScanPackages(std::move(Paths), Warn ? *Warn : FFeedbackContext::Get());
		return bPrepared;
	}
}
