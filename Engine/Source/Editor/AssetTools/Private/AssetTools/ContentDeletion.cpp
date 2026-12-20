#include "AssetDeleteModel.h"
#include "Misc/PackageFilePath.h"
#include "AssetTools/AssetCompanionOwnership.h"
#include "Misc/ContentFilesystem.h"
#include "Misc/FileHelper.h"
#include "AssetTools/DeleteItemsHost.h"
#include "Misc/ContentMountPaths.h"
#include "Misc/ContentPathInspection.h"
#include "Misc/MountPaths.h"
#include "Misc/Paths.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/Load.h"
#include "DObject/Package.h"

namespace Durin
{
	using namespace ContentStorage;
	namespace
	{
		struct FFolderEntry
		{
			bool Directory = false;
			bool AssetFile = false;
			std::filesystem::file_time_type Modified;
			FXxHash128 Hash{};
		};

		using FFolderContents = std::map<std::string, FFolderEntry>;

		auto CaptureFolders(const std::vector<std::string>& Roots, FFolderContents& Contents) -> bool
		{
			std::unordered_set<std::string> Packages;
			for (const auto& [Identity, Package] : CaptureAssetCatalogSnapshot().Assets)
				Packages.insert(Filesystem::NormalizePath(Package.PhysicalPath));

			const FMountPoint* SelectedMount = nullptr;
			for (const auto& Root : Roots)
			{
				const auto Mount = FContentMountPaths::ResolveMountPath(Root);
				if (!Mount || !Mount.Mount->bContentWritable ||
					(SelectedMount && SelectedMount != Mount.Mount) ||
					AreSamePath(Root, Mount.Mount->GetContentDir().generic_string())) return false;
				SelectedMount = Mount.Mount;
				std::error_code Error;
				std::filesystem::path Reparse;
				if (IsReparsePoint(SelectedMount->GetContentDir(), Error) || Error ||
					FindReparsePointInPath(SelectedMount->GetContentDir(), Root, Reparse, Error) || Error ||
					!std::filesystem::is_directory(Root, Error) || Error) return false;
				if (Contents.contains(Root)) continue;

				auto Capture = [&](const std::filesystem::path& Path) {
					const auto Name = Path.generic_string();
					if (FContentMountPaths::ResolveMountPath(Name).Mount != SelectedMount ||
						IsReparsePoint(Path, Error) || Error) return false;
					auto& Entry = Contents[Name];
					Entry.Directory = std::filesystem::is_directory(Path, Error);
					if (Error) return false;
					Entry.Modified = std::filesystem::last_write_time(Path, Error);
					if (Error || Entry.Directory) return !Error;
					if (!std::filesystem::is_regular_file(Path, Error) || Error) return false;
					if (PackageFiles::IsPackage(Path))
					{
						if (!Packages.contains(Name)) return false;
						Entry.AssetFile = true;
					}
					else
					{
						FAssetCompanionOwnership Ownership;
						if (QueryAssetCompanionOwnership(Path, Ownership) ||
							Ownership.State == EAssetCompanionOwnershipState::Ambiguous) return false;
						Entry.AssetFile = Ownership.State == EAssetCompanionOwnershipState::Owned;
					}
					const auto Hash = FFileHelper::HashFileXx128(Path);
					if (!Hash) return false;
					Entry.Hash = *Hash;
					return std::filesystem::last_write_time(Path, Error) == Entry.Modified && !Error;
				};
				if (!Capture(Root)) return false;
				for (std::filesystem::recursive_directory_iterator It(Root, Error), End;
					!Error && It != End; It.increment(Error))
					if (!Capture(It->path())) return false;
				if (Error) return false;
			}
			return true;
		}

		auto FoldersMatch(const std::vector<std::string>& Roots, const FFolderContents& Confirmed,
			bool AfterAssetDeletion) -> bool
		{
			FFolderContents Current;
			if (!CaptureFolders(Roots, Current)) return false;
			for (const auto& [Path, Entry] : Confirmed)
			{
				const auto It = Current.find(Path);
				if (It == Current.end())
				{
					if (AfterAssetDeletion && Entry.AssetFile) continue;
					return false;
				}
				const auto& Now = It->second;
				if (Now.Directory != Entry.Directory || Now.AssetFile != Entry.AssetFile ||
					Now.Hash != Entry.Hash || ((!AfterAssetDeletion || !Entry.Directory) &&
					Now.Modified != Entry.Modified)) return false;
				Current.erase(It);
			}
			return Current.empty();
		}

		auto CleanEmptyFolders(std::vector<std::string>& Directories, const std::vector<std::string>& Roots) -> int32
		{
			std::ranges::sort(Directories, std::greater{}, &std::string::size);
			int32 Removed = 0;
			for (const auto& Path : Directories)
			{
				std::error_code Error;
				if (!TransferPaths::SafePath(Path, true, nullptr) || !std::filesystem::is_directory(Path, Error) ||
					!std::filesystem::is_empty(Path, Error) || Error) continue;
				const std::filesystem::path Directory(Path);
#ifdef _WIN32
				if (!RemoveDirectoryW(Directory.c_str())) continue;
#else
				// A trailing slash requires a directory at the time of removal.
				if (!std::filesystem::remove(Directory / "", Error)) continue;
#endif
				if (std::ranges::any_of(Roots, [&](const auto& Root) { return AreSamePath(Path, Root); })) ++Removed;
			}
			return Removed;
		}
	}

	auto ObjectTools::Private::DeleteObjectsAndFolders(const ObjectTools::FDeleteItemsParameters& Parameters) -> ObjectTools::FDeleteItemsResult
	{
		std::vector<std::string> Roots;
		for (const auto& Folder : Parameters.FoldersToDelete)
		{
			const auto Mapped = FContentMountPaths::VirtualToPhysical(Folder);
			Roots.push_back(Filesystem::NormalizePath(Mapped.empty() ? Folder : Mapped));
		}
		std::ranges::sort(Roots);
		FFolderContents Confirmed;
		if (!CaptureFolders(Roots, Confirmed)) return {};
		FAssetDeleteModel Objects(Parameters.ObjectsToDelete);
		const auto Assets = CaptureAssetQuerySnapshot();
		for (const auto& [Identity, Asset] : Assets.Assets)
		{
			const auto Resolved = FMountPaths::ResolveAssetPath(Identity.GetPackagePath().GetView());
			if (!Resolved) continue;
			const auto Physical = PackageFiles::ExistingOrDestination(Resolved->PhysicalPath, LivePackageExtension(Identity.GetPackagePath())).value_or(std::filesystem::path{}).generic_string();
			const bool Covered = std::ranges::any_of(Roots, [&](const auto& Folder) {
				std::filesystem::path Relative;
				return FPaths::TryMakeLexicalRelativePath(Physical, Folder, Relative);
			});
			if (!Covered) continue;
			auto* Package = FindResidentPackage(Identity.GetPackagePath());
			if (!Package) Package = LoadPackage(Identity.GetPackagePath());
			auto* Object = Package ? Package->FindTopLevelAsset(FName(Identity.GetAssetName())) : nullptr;
			if (!Object) return ObjectTools::FDeleteItemsResult{};
			Objects.AddObjectToDelete(Object);
		}
		const bool HasObjects = !Objects.GetPendingDeletedAssets().empty();
		if (HasObjects && (!ObjectTools::Private::ScanDeleteModel(Objects, Parameters.AllowCancelDuringDelete) || !Objects.CanDelete())) return {};
		std::vector<std::string> Directories;
		for (const auto& [Path, Entry] : Confirmed)
			if (Entry.Directory) Directories.push_back(Path);
		if (Parameters.bShowConfirmation && !ObjectTools::Private::ConfirmDelete(
			HasObjects ? &Objects : nullptr, Directories, Parameters.AllowCancelDuringDelete)) return {};
		if (!FoldersMatch(Roots, Confirmed, false)) return {};
		if (HasObjects && !Objects.DoDelete()) return {};
		ObjectTools::FDeleteItemsResult Result{.ObjectsDeleted = Objects.GetDeletedObjectCount()};
		if (!HasObjects || FoldersMatch(Roots, Confirmed, true))
			Result.FoldersDeleted = CleanEmptyFolders(Directories, Roots);
		return Result;
	}
}
