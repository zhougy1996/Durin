#include "Asset/RegistryOperations.h"
#include "Asset/AssetWriteErrors.h"
#include "AssetDeletionInternal.h"
#include "AssetDeleteModelPrivate.h"
#include "Asset/Load.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "DObject/Class.h"
#include "Asset/PackageRemoval.h"
#include "AssetRegistry/References.h"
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
		if (auto Error = ValidatePackages(ConfirmedBytes))
		{
			bPrepared = false;
			return Error;
		}

		// Release checks the revision, package identities, loading state and live
		// references for the entire confirmed selection before retiring any graph.
		std::vector<FPackagePath> Paths;
		Paths.reserve(Entries.size());
		for (const auto& Entry : Entries) Paths.push_back(Entry.PackagePath);
		const auto& Records = PreparedReferences.Packages;
		if (auto Released = ReleasePackagesForRemoval(Paths, Records, PreparedReferences.Revision, Owners, true); !Released)
			return std::move(Released.error());
		if (GetAssetCatalogRevision() != PreparedReferences.Revision
			|| std::ranges::any_of(Paths, IsAssetRegistryProjectionFenced))
		{
			// Release callbacks have run. Never retry this attempt or start file removal.
			bPrepared = false;
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Registry changed during release. Package files were retained."};
		}
		bExecuted = true;
		bool bRemovedAny = false;
		std::optional<UnifiedError::FError> DeleteError;
		for (const auto& Entry : Entries)
		{
			std::vector<std::filesystem::path> Files{Records.at(Entry.PackagePath).PhysicalPath};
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
		else if (!Paths.empty())
		{
			auto Published = PublishPackageRemoval(Paths, Records, PreparedReferences.Revision);
			if (Published) return {};
			DeleteError = std::move(Published.error());
			const bool bRegistryUpdatePending = !DeleteError->Is({"File", "IoError"}) && MissingFileCount == ConfirmedBytes.size();
			DeleteError->PushContext("operation", bRegistryUpdatePending
				? "Destructive deletion committed; Registry reconcile is required."
				: "Deletion could not publish catalog removal; prepare a new operation before retrying.");
		}
		if (bRemovedAny || MissingFileCount != 0) FenceAssetRegistryProjection(Paths);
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
		if (!ReferenceScan)
			PreparedReferences = CaptureAssetReferencers(SortedPaths, EAssetReferencerRecords::TargetsAndNonSoftSources);
		auto& Snapshot = PreparedReferences;
		if (!RevalidateAssetReferencers(Snapshot))
		{
			Feedback.Error("Deletion participants changed during analysis.");
			return false;
		}

		std::vector<std::string> Errors;
		for (const FPackagePath& Path : SortedPaths)
		{
			const auto* Data = Snapshot.FindExact(Path);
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
			FAssetDeletionEntry Entry{.PackagePath = Data->PackagePath};
			if (IsPackageLoading(Path))
				Errors.push_back(std::format("Asset {} is currently loading.", Path.ToString()));
			if (auto Error = AssetToolsPrivate::InspectAssetCompanionFiles(*Data, Entry.CompanionFiles))
				Errors.push_back(std::format("Asset {} failed companion inspection. {}", Path.ToString(), Error->ToString()));
			Entries.push_back(std::move(Entry));
		}
		FPackagePath BlockedPackage;
		if (const auto References = ValidatePackageRemovalReferences(SortedPaths, &BlockedPackage, Owners); !References)
			Errors.push_back(std::format("Asset {} cannot be deleted. {}", BlockedPackage.ToString(), References.error().ToString()));
		if (auto Result = Settings.Read(); !Result) Errors.push_back(Result.error().ToString());

		std::vector<std::string> Warnings;
		for (const auto& Path : SortedPaths)
		{
			size_t SoftReferencerCount = 0;
			const auto Incoming = Snapshot.Incoming.find(Path);
			if (Incoming == Snapshot.Incoming.end())
			{
				Feedback.Error("The deletion selection changed during reference analysis.");
				return false;
			}
			for (const auto& Edge : Incoming->second)
			{
				if (DeletionSet.contains(Edge.SourcePackage)) continue;
				if (Edge.Kind == EAssetReferenceKind::SoftObject)
				{
					++SoftReferencerCount; // One edge per source, target and kind.
					continue;
				}
				const auto* Other = Snapshot.FindExact(Edge.SourcePackage);
				// Redirect hard blockers have dedicated actionable closure diagnostics.
				if (!Other || (!Other->TopLevelAssets.empty() && std::ranges::all_of(Other->TopLevelAssets, &FAssetData::IsRedirector))) continue;
				Errors.push_back(std::format("Asset {} is referenced by {}.", Path.ToString(), Edge.SourcePackage.ToString()));
			}
			if (SoftReferencerCount != 0)
				Warnings.push_back(std::format(
					"Deleting {} leaves {} package(s) with dangling soft references. Review the referencers before confirming.",
					Path.ToString(), SoftReferencerCount));
		}

		std::vector<std::filesystem::path> CompanionScope;
		std::unordered_map<std::string, std::vector<FPackagePath>> CompanionOwners;
		for (const auto& Entry : Entries)
			for (const auto& File : Entry.CompanionFiles)
			{
				CompanionScope.push_back(File);
				CompanionOwners[File.generic_string()].push_back(Entry.PackagePath);
			}
		if (!CompanionScope.empty())
		{
			// A shared file need not imply a package reference.
			auto Catalog = CaptureCompanionCandidates(CompanionScope, DeletionSet);
			if (Catalog.Revision != PreparedReferences.Revision)
			{
				Feedback.Error("Asset registry changed during companion inspection.");
				return false;
			}
			CompanionCandidates = std::move(Catalog.Assets);
			for (const auto& [OwnerPath, Candidate] : CompanionCandidates)
			{
				std::vector<std::filesystem::path> Files;
				if (AssetToolsPrivate::InspectAssetCompanionFiles(Candidate, Files)) continue;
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
						Entry.PackagePath.ToString(), File.generic_string()));
				for (const FPackagePath& Owner : FileOwners)
					if (!DeletionSet.contains(Owner))
						Errors.push_back(std::format("Asset {} has companion file {} owned by {} outside the deletion set.",
							Entry.PackagePath.ToString(), File.generic_string(), Owner.ToString()));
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

	auto FAssetDeleteModel::FImpl::RevalidateSelection() -> std::optional<UnifiedError::FError>
	{
		const auto PreviousRevision = PreparedReferences.Revision;
		if (!RevalidateAssetReferencers(PreparedReferences))
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Deletion participants changed after confirmation."};
		if (PreviousRevision != PreparedReferences.Revision)
		{
			// Partial exports use a separate per-file ownership check during analysis.
			if (!Partial.empty())
				return UnifiedError::FError{AssetWriteErrors::StaleData, "Reconfirm partial exports after catalog changes."};
			std::vector<std::filesystem::path> Scope;
			for (const auto& Entry : Entries) Scope.append_range(Entry.CompanionFiles);
			if (!Scope.empty())
			{
				std::unordered_set<FPackagePath> Selected;
				for (const auto& Entry : Entries) Selected.insert(Entry.PackagePath);
				const auto Current = CaptureCompanionCandidates(Scope, Selected);
				if (Current.Revision != PreparedReferences.Revision || Current.Assets != CompanionCandidates)
					return UnifiedError::FError{AssetWriteErrors::StaleData, "Potential companion owners changed after confirmation."};
			}
		}
		return {};
	}

	auto FAssetDeleteModel::FImpl::ValidatePackages(
		std::unordered_map<std::string, FXxHash128>& ConfirmedBytes) -> std::optional<UnifiedError::FError>
	{
		if (GetAssetRuntimeConfiguration().IsCooked())
			return UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cooked content cannot be deleted."};
		if (auto Error = RevalidateSelection()) return Error;
		for (const auto& Entry : Entries)
		{
			std::vector<std::filesystem::path> Files;
			if (auto Error = AssetToolsPrivate::InspectAssetCompanionFiles(PreparedReferences.Packages.at(Entry.PackagePath), Files)) return Error;
			if (Files != Entry.CompanionFiles)
				return UnifiedError::FError{AssetWriteErrors::StaleData, "Selected companion files changed after confirmation."};
		}
		std::unordered_map<FPackagePath, std::vector<std::filesystem::path>> Companions;
		for (const auto& [Path, Data] : CompanionCandidates)
		{
			std::vector<std::filesystem::path> Files;
			if (AssetToolsPrivate::InspectAssetCompanionFiles(Data, Files)) continue;
			Companions.emplace(Path, std::move(Files));
		}
		if (Companions != OutsideCompanions)
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Companion ownership changed after confirmation."};

		for (const auto& Entry : Entries)
		{
			std::vector<std::filesystem::path> Files = Entry.CompanionFiles;
			Files.push_back(PreparedReferences.Packages.at(Entry.PackagePath).PhysicalPath);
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
		Residents.clear();
		CompanionCandidates.clear();
		Settings = {};
		OutsideCompanions.clear();
		TGuardValue Busy(bBusy, true);
		bPrepared = ScanPackages(std::move(Paths), Warn ? *Warn : FFeedbackContext::Get());
		return bPrepared;
	}
}
