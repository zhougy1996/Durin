#include "Asset/RegistryOperations.h"
#include "Asset/AssetWriteErrors.h"
#include "AssetDeletionInternal.h"
#include "AssetDeleteModelPrivate.h"
#include "ProjectReferences.h"
#include "Project/Project.h"
#include "Asset/Load.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "DObject/Class.h"
#include "Asset/PackageRemoval.h"
#include "Asset/PackageEditing.h"
#include "Asset/PackageSerialization.h"
#include "AssetRegistry/References.h"
#include "AssetRegistry/Publication.h"
#include "DObject/Package.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ContentPathInspection.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	auto AssetToolsPrivate::CanDeleteFile(const std::filesystem::path& Path) -> bool
	{
		const auto Mount = ContentStorage::FContentMountPaths::ResolveMountPath(Path.generic_string());
		if (!Mount || !Mount.Mount->bContentWritable) return false;
		std::error_code Error;
		std::filesystem::path Reparse;
		if (ContentStorage::FindReparsePointInPath(Mount.Mount->GetContentDir(), Path, Reparse, Error) || Error) return false;
		const auto Status = std::filesystem::status(Path, Error);
		return !Error && std::filesystem::is_regular_file(Status)
			&& (Status.permissions() & std::filesystem::perms::owner_write) != std::filesystem::perms::none;
	}

	FAssetDeleteModel::FImpl::FShape::FShape(DPackage* Package)
		: Resident(Package), bWasDirty(Package->IsDirty())
	{
		for (auto* Export : Package->GetTopLevelAssets()) Exports.emplace_back(Export);
	}

	auto FAssetDeleteModel::FImpl::FShape::Resolve(const FPackagePath& Path) const -> DPackage*
	{
		auto* Package = Cast<DPackage>(Resident.Get());
		if (!Package || Package->GetPackagePathIdentity() != Path || Package->IsDirty() != bWasDirty
			|| Package->HasAnyInternalFlags(EObjectInternalFlags::RootSet) || IsPackageLoading(Path)
			|| !std::ranges::equal(Package->GetTopLevelAssets(), Exports, {}, [](auto* Object) { return FObjectKey(Object); }))
			return nullptr;
		return Package;
	}

	auto FAssetDeleteModel::FImpl::ShapesMatch() const -> bool
	{
		return std::ranges::all_of(Shapes, [](const auto& Pair) { return Pair.second.Resolve(Pair.first) != nullptr; });
	}

	auto FAssetDeleteModel::FImpl::FConfirmedFile::Confirm() -> std::optional<UnifiedError::FError>
	{
		if (!AssetToolsPrivate::CanDeleteFile(Path))
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Deletion file is no longer writable."};
		const auto Hashed = FFileHelper::HashFileXx128(Path);
		if (!Hashed) return ToError(Hashed.error());
		Hash = *Hashed;
		return {};
	}

	auto FAssetDeleteModel::FImpl::FConfirmedFile::IsCurrent() const -> bool
	{
		const auto Actual = FFileHelper::HashFileXx128(Path);
		return Actual && *Actual == Hash && AssetToolsPrivate::CanDeleteFile(Path);
	}

	auto FAssetDeleteModel::FImpl::FPartial::CaptureFiles(const FPackageData& Data) -> bool
	{
		std::vector<std::filesystem::path> Companions;
		if (AssetToolsPrivate::InspectAssetCompanionFiles(Data, Companions)) return false;
		Files.reserve(1 + Companions.size());
		Files.push_back({.Path = Data.PhysicalPath});
		for (auto& File : Companions) Files.push_back({.Path = std::move(File)});
		for (auto& File : Files)
			if (File.Confirm()) return false;
		return true;
	}

	auto FAssetDeleteModel::FImpl::DeletePackages() -> FRemovalResult
	{
		if (bBusy || !std::exchange(bPrepared, false))
			return {.Error = UnifiedError::FError{AssetWriteErrors::StaleData,
				"Only a prepared asset deletion job can execute."}};
		TGuardValue Busy(bBusy, true);
		std::vector<FConfirmedFile> ConfirmedFiles;
		if (auto Error = ValidatePackages(ConfirmedFiles)) return {.Error = std::move(Error)};

		// Release checks the revision, package identities, loading state and live
		// references for the entire confirmed selection before retiring any graph.
		std::vector<FPackagePath> Paths;
		Paths.reserve(Entries.size());
		for (const auto& Entry : Entries) Paths.push_back(Entry.PackagePath);
		const auto& Records = PreparedReferences.Packages;
		if (auto Released = ReleasePackagesForRemoval(Paths, Records, PreparedReferences.Revision, Owners, true); !Released)
			return {.Error = std::move(Released.error())};
		// Release may publish unrelated changes. Advance the original query only
		// if its participants still match, then publish against that revision.
		if (!Paths.empty())
		{
			if (auto Error = RevalidateSelection())
				return {.Error = Error->PushContext("operation", "Release completed. Package files were retained.")};
			if (auto Error = ValidateCompanionOwnership(PreparedReferences.Revision)) return {.Error = std::move(Error)};
			if (!ProjectWarningsCurrent() || GetAssetCatalogRevision() != PreparedReferences.Revision
				|| std::ranges::any_of(Paths, [](const auto& Path) { return FindResidentPackage(Path) || IsPackageLoading(Path); }))
				return {.Error = UnifiedError::FError{AssetWriteErrors::StaleData, "Deletion changed during release. Package files were retained."}};
		}
		bool bRemovedAny = false;
		std::optional<UnifiedError::FError> DeleteError;
		for (const auto& File : ConfirmedFiles)
		{
			// Release callbacks can change bytes without publishing a catalog change.
			if (!File.IsCurrent())
			{
				DeleteError.emplace(AssetWriteErrors::StaleData, "Deletion file changed immediately before destruction.");
				break;
			}
			std::error_code Error;
			if (!std::filesystem::remove(File.Path, Error) || Error)
			{
				DeleteError.emplace(AssetWriteErrors::IoError, "Could not remove " + File.Path.generic_string());
				break;
			}
			bRemovedAny = true;
		}

		// A removed file can reappear, and a failed removal can race another writer.
		size_t MissingFileCount = 0;
		for (const auto& File : ConfirmedFiles)
		{
			std::error_code Error;
			const auto Status = std::filesystem::symlink_status(File.Path, Error);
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
			if (Published) return {.bAccepted = true};
			DeleteError = std::move(Published.error());
			const bool bRegistryUpdatePending = !DeleteError->Is({"File", "IoError"}) && MissingFileCount == ConfirmedFiles.size();
			DeleteError->PushContext("operation", bRegistryUpdatePending
				? "Destructive deletion committed; Registry reconcile is required."
				: "Deletion could not publish catalog removal; prepare a new operation before retrying.");
		}
		if (bRemovedAny || MissingFileCount != 0) FenceAssetRegistryProjection(Paths);
		return {.bAccepted = true, .Error = std::move(DeleteError)};
	}

	auto FAssetDeleteModel::FImpl::DeletePartialPackages() -> void
	{
		for (const auto& Selection : Partial)
		{
			const auto& Path = Selection.Path;
			const auto& Shape = Shapes.at(Path);
			auto* Package = Shape.Resolve(Path);
			if (!Package || !CheckAssetPackageMutationAllowed() || !ProjectWarningsCurrent(&Selection))
			{
				FFeedbackContext::Get().Error("Remaining deletion package changed before mutation.");
				break;
			}
			RefreshRoots(); // Earlier effects have retired some of the pending objects.
			// A preceding removal or sibling save can change the remaining edges.
			// Only the current package is inspected in this pass.
			const auto* Original = PreparedReferences.FindExact(Path);
			std::optional<FAssetReferencerQuery> Updated;
			if (PreparedReferences.Revision != GetAssetCatalogRevision())
				Updated = CaptureAssetReferencers(std::array{Path}, EAssetReferencerRecords::TargetsAndNonSoftSources);
			auto& Current = Updated ? *Updated : PreparedReferences;
			const auto* Record = Current.FindExact(Path);
			// Losing a registered target must never turn a persisted edit into an
			// in-memory deletion. Initially unsaved packages must remain absent.
			if (FindResidentPackage(Path) != Package
				|| (Original ? !Record || *Record != *Original : Record != nullptr)
				|| !RevalidateAssetReferencers(Current))
			{
				FFeedbackContext::Get().Error("Remaining deletion package changed before mutation.");
				break;
			}
			AssetToolsPrivate::FDeleteReferenceScan PartialScan(Roots, Current);
			const bool Safe = std::ranges::all_of(Selection.Objects, [&](FPendingDelete* Item) {
				auto* Object = Item->GetObject();
				if (!Object || Object->GetPackage() != Package || HasDeletionBlocker(Object)) return false;
				Item->CheckForReferences(Roots, Owners, PartialScan);
				return !Item->bNativeOwner && !Item->RemainingDiskReferences && !Item->RemainingMemoryReferences;
			});
			if (auto Error = ValidateCompanionOwnership(Current.Revision, &Selection))
			{
				FFeedbackContext::Get().Error(Error->ToString());
				break;
			}
			if (!Safe || !Selection.FilesAreCurrent() || Current.Revision != GetAssetCatalogRevision() || Shape.Resolve(Path) != Package)
			{
				FFeedbackContext::Get().Error("Remaining deletion participants changed after an earlier committed effect.");
				break;
			}
			const TStrongObjectPtr<DObject> PackageLifetime(Package);
			for (const auto* Item : Selection.Objects) MarkObjectHierarchyAsGarbage(Item->GetObject());
			Package->MarkDirty();
			if (Original)
			{
				const auto Report = SavePackageDetailed(Package);
				if (!Report)
				{
					if (Report.State != EPackageWriteState::NotCommitted && !Report.IsCommitted())
						FenceAssetRegistryProjection(std::array{Package->GetPackagePathIdentity()});
					if (Report.Error) FFeedbackContext::Get().Error(Report.Error->ToString());
				}
				if (Shape.bWasDirty) Package->MarkDirty();
			}
		}
	}

	auto FAssetDeleteModel::FImpl::ReadProjectWarnings(const FPartial* Only) const
		-> std::expected<FProjectWarnings, UnifiedError::FError>
	{
		FProjectWarnings Result;
		const auto* Project = GetCurrentProject();
		if (!Project) return Result;
		Result.ProjectFile = Project->ProjectFile;
		AssetToolsPrivate::FProjectReferences Settings;
		if (auto Read = Settings.Read(); !Read) return std::unexpected(std::move(Read.error()));

		auto Collect = [&](const FPackagePath& Path, const FPartial* Selection) {
			auto Check = [&](std::string_view Key, FSoftObjectPath Target) {
				if (Target.GetPackagePath() != Path) return;
				if (Selection)
				{
					if (Target.IsPackage() && !ResolveLevelPackage(Path, Target)) return;
					if (std::ranges::none_of(Selection->Objects, [&](const auto* Item) {
						auto* Object = Item->GetObject();
						return Object && Object->GetObjectPath() == Target.ToString();
					})) return;
				}
				Result.ByPackage[Path].emplace_back(Key, std::move(Target));
			};
			Check("Editor.StartupMap", FSoftObjectPath(Settings.StartupMap));
			Check("Game.DefaultData", Settings.DefaultData);
			Check("Game.DefaultLevel", FSoftObjectPath(Settings.DefaultLevel));
		};
		if (!Only)
			for (const auto& Entry : Entries) Collect(Entry.PackagePath, nullptr);
		const auto Selections = Only ? std::span{Only, 1} : std::span{Partial};
		for (const auto& Selection : Selections) Collect(Selection.Path, &Selection);
		return Result;
	}

	auto FAssetDeleteModel::FImpl::ProjectWarningsCurrent(const FPartial* Only) const -> bool
	{
		const auto Current = ReadProjectWarnings(Only);
		if (!Current || Current->ProjectFile != ProjectWarnings.ProjectFile) return false;
		if (!Only) return Current->ByPackage == ProjectWarnings.ByPackage;

		// Earlier removals may already have retired other confirmed targets.
		const auto Before = ProjectWarnings.ByPackage.find(Only->Path);
		if (Before == ProjectWarnings.ByPackage.end()) return Current->ByPackage.empty();
		const auto After = Current->ByPackage.find(Before->first);
		return After != Current->ByPackage.end() && Before->second == After->second;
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

			if (!ReferenceScan)
			{
				if (auto* Loaded = FindResidentPackage(Path)) Shapes.try_emplace(Path, Loaded);
			}
			FAssetDeletionEntry Entry{.PackagePath = Data->PackagePath};
			if (IsPackageLoading(Path))
				Errors.push_back(std::format("Asset {} is currently loading.", Path.ToString()));
			if (auto Error = AssetToolsPrivate::InspectAssetCompanionFiles(*Data, Entry.CompanionFiles))
				Errors.push_back(std::format("Asset {} failed companion inspection. {}", Path.ToString(), Error->ToString()));
			if (!AssetToolsPrivate::CanDeleteFile(Data->PhysicalPath)
				|| !std::ranges::all_of(Entry.CompanionFiles, AssetToolsPrivate::CanDeleteFile))
				Errors.push_back(std::format("Asset {} has protected files.", Path.ToString()));
			Entries.push_back(std::move(Entry));
		}
		FPackagePath BlockedPackage;
		if (const auto References = ValidatePackageRemovalReferences(SortedPaths, &BlockedPackage, Owners); !References)
			Errors.push_back(std::format("Asset {} cannot be deleted. {}", BlockedPackage.ToString(), References.error().ToString()));
		if (auto Result = ReadProjectWarnings()) ProjectWarnings = std::move(*Result);
		else Errors.push_back(Result.error().ToString());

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

		if (auto Error = ValidateCompanionOwnership(PreparedReferences.Revision)) Errors.push_back(Error->ToString());

		std::ranges::sort(Errors);
		for (const auto& Error : Errors) Feedback.Error(Error);

		for (const auto& [Path, References] : ProjectWarnings.ByPackage)
		{
			std::string Names;
			for (const auto& [Key, Target] : References)
			{
				if (!Names.empty()) Names += ", ";
				Names += Key;
			}
			Warnings.push_back(std::format("Deleting {} leaves {} dangling project setting(s) ({}). Update those settings before confirming.",
				Path.ToString(), References.size(), Names));
		}
		std::ranges::sort(Warnings);
		for (const auto& Warning : Warnings)
		{
			ConfirmationWarnings += '\n';
			ConfirmationWarnings += Warning;
			Feedback.Warning(Warning);
		}
		return Errors.empty();
	}

	auto FAssetDeleteModel::FImpl::ValidateCompanionOwnership(uint64 Revision, const FPartial* Only) const -> std::optional<UnifiedError::FError>
	{
		// Selected headers have already been inspected. A partial package keeps
		// its main file first and must also own the bulk file it may rewrite.
		std::vector<std::filesystem::path> Files;
		std::unordered_set<FPackagePath> Owners;
		const auto Whole = Only ? std::span<const FAssetDeletionEntry>{} : std::span{Entries};
		for (const auto& Entry : Whole)
		{
			if (Entry.CompanionFiles.empty()) continue;
			Owners.insert(Entry.PackagePath);
			Files.append_range(Entry.CompanionFiles);
		}
		const auto Selections = Only ? std::span{Only, 1} : std::span{Partial};
		for (const auto& Selection : Selections)
		{
			if (Selection.Files.size() < 2) continue;
			Owners.insert(Selection.Path);
			for (const auto& File : std::span{Selection.Files}.subspan(1)) Files.push_back(File.Path);
		}
		if (Files.empty()) return {};
		if (Files.size() > 1)
		{
			std::unordered_set<std::filesystem::path> Unique;
			for (const auto& File : Files)
				if (!Unique.insert(FPaths::MakePathComparisonKey(File)).second)
					return UnifiedError::FError{AssetWriteErrors::InUse, "Selected assets share a companion file."};
		}

		const auto Outside = CaptureCompanionCandidates(Files, Owners);
		if (Outside.Revision != Revision)
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Registry changed during companion inspection."};
		for (const auto& [Path, Data] : Outside.Assets)
		{
			bool OwnsBulk;
			if (auto Error = AssetToolsPrivate::InspectPotentialCompanionOwner(Data, OwnsBulk)) return Error;
			if (OwnsBulk)
				return UnifiedError::FError{AssetWriteErrors::InUse,
					std::format("Package {} also owns a selected companion file.", Path.ToString())};
		}
		return {};
	}

	auto FAssetDeleteModel::FImpl::RevalidateSelection() -> std::optional<UnifiedError::FError>
	{
		// The query covers whole and partial targets, including absent records.
		// ValidatePackages checks their companion owners at the accepted revision.
		if (!RevalidateAssetReferencers(PreparedReferences))
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Deletion participants changed after confirmation."};
		return {};
	}

	auto FAssetDeleteModel::FImpl::ValidatePackages(
		std::vector<FConfirmedFile>& ConfirmedFiles) -> std::optional<UnifiedError::FError>
	{
		if (GetAssetRuntimeConfiguration().IsCooked())
			return UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cooked content cannot be deleted."};
		if (auto Error = RevalidateSelection()) return Error;
		ConfirmedFiles.reserve(Entries.size());
		for (const auto& Entry : Entries)
		{
			const auto& Data = PreparedReferences.Packages.at(Entry.PackagePath);
			std::vector<std::filesystem::path> Files;
			if (auto Error = AssetToolsPrivate::InspectAssetCompanionFiles(Data, Files)) return Error;
			if (Files != Entry.CompanionFiles)
				return UnifiedError::FError{AssetWriteErrors::StaleData, "Selected companion files changed after confirmation."};

			// Preserve removal order within each package, even on partial failure.
			ConfirmedFiles.push_back({.Path = Data.PhysicalPath});
			for (auto& File : Files) ConfirmedFiles.push_back({.Path = std::move(File)});
		}
		if (auto Error = ValidateCompanionOwnership(PreparedReferences.Revision)) return Error;

		if (!std::ranges::all_of(Partial, &FPartial::FilesAreCurrent))
			return UnifiedError::FError{AssetWriteErrors::StaleData, "A partial package file changed after confirmation."};
		for (auto& File : ConfirmedFiles)
			if (auto Error = File.Confirm()) return Error;

		if (!ProjectWarningsCurrent())
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Project deletion warnings changed or could not be verified."};
		if (!ShapesMatch())
			return UnifiedError::FError{AssetWriteErrors::StaleData, "The live deletion selection or its unsaved changes changed after confirmation."};
		return {};
	}

	auto FAssetDeleteModel::FImpl::PreparePackages(std::vector<FPackagePath> Paths, FFeedbackContext* Warn) -> bool
	{
		if (bBusy) return false;
		bPrepared = false;
		Entries.clear();
		ConfirmationWarnings.clear();
		if (!ReferenceScan) Shapes.clear();
		ProjectWarnings = {};
		TGuardValue Busy(bBusy, true);
		bPrepared = ScanPackages(std::move(Paths), Warn ? *Warn : FFeedbackContext::Get());
		return bPrepared;
	}
}
