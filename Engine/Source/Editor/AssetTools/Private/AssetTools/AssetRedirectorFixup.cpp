#include "AssetTools/AssetRenameReferences.h"
#include "AssetTools/AssetDeletionInternal.h"
#include "Asset/AssetWriteErrors.h"
#include "Asset/Load.h"
#include "Asset/PackageEditing.h"
#include "Asset/PackageRemoval.h"
#include "AssetRegistry/PackageHeader.h"
#include "AssetRegistry/Publication.h"
#include "DObject/Package.h"
#include "Misc/ContentPathInspection.h"
#include "Misc/FeedbackContext.h"
#include "Misc/FileHelper.h"

namespace Durin::AssetToolsPrivate
{
	auto RemoveRedirectors(std::span<const FPackagePath> Paths, const FAssetRegistrySnapshot& Snapshot,
		FProjectReferences& Settings)
		-> std::optional<UnifiedError::FError>
	{
		if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) return Guard.error();
		if (!Snapshot.References.IsComplete())
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Incomplete reference index during Fix Up."};
		const auto Revision = Snapshot.Revision;
		std::vector<FPackageData> Removal;
		for (const auto& Path : Paths)
		{
			const auto* Data = Snapshot.Catalog.FindExact(Path);
			if (!Data || Data->TopLevelAssets.empty() || !std::ranges::all_of(Data->TopLevelAssets, &FAssetData::IsRedirector)
				|| !Snapshot.ResolvePackagePath(Path) || IsAssetRegistryProjectionFenced(Path))
				return UnifiedError::FError{AssetWriteErrors::InvalidData, "Cannot retire redirector " + Path.ToString()};
			for (const auto& Edge : Snapshot.References.FindReferencers(Path))
				if (!std::ranges::contains(Paths, Edge.SourcePackage))
					return UnifiedError::FError{AssetWriteErrors::InUse, std::format(
						"{} still references {} after saving.", Edge.SourcePackage.ToString(), Path.ToString())};
			Removal.push_back(*Data);
		}

		// Only alias preimages need separate recovery. Referencers use ordinary package saves.
		struct FBackups
		{
			std::vector<std::filesystem::path> Roots, Files;
			bool Retain = false;
			~FBackups()
			{
				std::error_code Error;
				if (Retain)
				{
					for (const auto& Root : Roots) FFeedbackContext::Get().Warning("Recovery backup: " + Root.generic_string());
					return;
				}
				for (const auto& File : Files) std::filesystem::remove(File, Error);
				for (const auto& Root : Roots) std::filesystem::remove(Root, Error);
			}
		} Backups;
		const auto Directory = std::format("operation-{}", std::chrono::steady_clock::now().time_since_epoch().count());
		std::vector<FXxHash128> Hashes;
		for (const auto& Data : Removal)
		{
			const auto& File = Data.PhysicalPath;
			const auto Mount = ContentStorage::FContentMountPaths::ResolveMountPath(File);
			if (!Mount || !CanDeleteFile(File))
				return UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cannot remove redirector " + File};
			auto Bytes = FFileHelper::LoadFileToArray(File);
			if (!Bytes) return ToError(Bytes.error());
			FAssetPackageHeader Header;
			const auto Hash = FXxHash128::HashBuffer(*Bytes);
			const auto* Resident = FindResidentPackage(Data.PackagePath);
			if (!ReadAssetPackageHeaderBytes(*Bytes, Bytes->size(), 0, Data.PackagePath, Header, false)
				|| Header.TopLevelAssets != Data.TopLevelAssets || (Resident && Resident->GetDiskImageDigest() != Hash))
				return UnifiedError::FError{AssetWriteErrors::StaleData, "Redirector changed on disk: " + File};

			const std::filesystem::path Content(Mount.Mount->GetContentDir());
			const auto Root = Content / ".durin-asset-mutation" / Directory;
			if (!std::ranges::contains(Backups.Roots, Root))
			{
				std::error_code Error;
				std::filesystem::path Reparse;
				std::filesystem::create_directory(Root.parent_path(), Error);
				if (Error || ContentStorage::FindReparsePointInPath(Content, Root.parent_path(), Reparse, Error)
					|| Error || !std::filesystem::create_directory(Root, Error))
					return UnifiedError::FError{AssetWriteErrors::IoError, "Cannot create recovery directory " + Root.generic_string()};
				Backups.Roots.push_back(Root);
			}
			const auto Backup = Root / std::format("pre-{:08}.tmp", Hashes.size());
			if (auto Saved = FFileHelper::SaveArrayToFileAtomically(*Bytes, Backup); !Saved) return ToError(Saved.error());
			Backups.Files.push_back(Backup);
			Hashes.push_back(Hash);
		}

		Backups.Retain = true;
		if (auto Error = Settings.Fixup(Paths)) return Error;
		if (auto Released = ReleasePackagesForRemoval(Removal, Revision); !Released)
		{
			Released.error().PushContext("redirector", Paths.front().ToString());
			return std::move(Released.error());
		}
		// Release callbacks can change the catalog or the files before physical removal.
		for (size_t Index = 0; Index < Removal.size(); ++Index)
		{
			const auto& File = Removal[Index].PhysicalPath;
			const auto Current = FFileHelper::HashFileXx128(File);
			if (!CanDeleteFile(File) || !Current || *Current != Hashes[Index] || GetAssetCatalogRevision() != Revision)
			{
				FenceAssetRegistryProjection(Paths);
				return UnifiedError::FError{AssetWriteErrors::StaleData, "Redirector changed before removal: " + File};
			}
			std::error_code Error;
			if (!std::filesystem::remove(File, Error))
			{
				if (Index || !Error) FenceAssetRegistryProjection(Paths);
				return UnifiedError::FError{AssetWriteErrors::IoError, "Cannot remove redirector " + File};
			}
		}
		if (auto Published = PublishPackageRemoval(Removal, Revision); !Published)
		{
			FenceAssetRegistryProjection(Paths);
			return std::move(Published.error());
		}
		Backups.Retain = false;
		return {};
	}
}
