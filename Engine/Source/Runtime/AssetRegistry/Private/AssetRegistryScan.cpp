#include "AssetRegistryScanInternal.h"
#include "Misc/PackageFilePath.h"

#include "Misc/FileTime.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"

namespace Durin::AssetPrivate
{
	namespace
	{
		auto Error(EAssetRegistryError Code, FAssetRegistryErrorContext Context) -> FAssetRegistryResult
		{
			return {Code, std::move(Context)};
		}
	}

	auto ScanMountedAssetMetadata(EAssetRegistryScanMode Mode,
		FAssetRegistryScanCandidate& OutCandidate) -> void
	{
		FAssetRegistryScanCandidate Result;
		std::unordered_map<std::string, FRegistryCacheEntry> CachedEntries;
		std::unordered_set<std::string> SeenCachedIdentities;
		const std::vector<std::string> MountManifest = GetMountManifest();
		const bool bCacheLoaded = LoadRegistryCache(
			MountManifest, CachedEntries, Result.CacheWarning);

		for (const FMountPoint& Mount : FMountPaths::GetRegisteredMountPoints())
		{
			if (!Mount.bAutoScan) continue;
			const std::filesystem::path AssetRoot = Mount.GetContentDir();
			std::error_code Ec;
			if (!std::filesystem::exists(AssetRoot, Ec)) continue;
			for (std::filesystem::recursive_directory_iterator It(AssetRoot, Ec), End;
				!Ec && It != End; It.increment(Ec))
			{
				std::error_code FileEc;
				if (!It->is_regular_file(FileEc) || !PackageFiles::IsPackage(It->path()))
					continue;
				++Result.Stats.Enumerated;
				if (const auto ErrorCode = PackageFiles::CheckAlternate(It->path()))
				{
					const bool bConflict = ErrorCode == std::errc::file_exists;
					Result.Errors.push_back(Error(bConflict ? EAssetRegistryError::AlreadyExists : EAssetRegistryError::IoError,
						{.Reason = bConflict ? EAssetRegistryFailure::DuplicatePath : EAssetRegistryFailure::FingerprintFailed,
							.Path = It->path().generic_string() + " and " + PackageFiles::Alternate(It->path()).generic_string(),
							.SystemError = ErrorCode}));
					++Result.Stats.Failed;
					continue;
				}
				FPackagePath DiskPath;
				std::filesystem::path Relative = std::filesystem::relative(
					It->path(), AssetRoot, FileEc).lexically_normal();
				const std::string RelativeString = Relative.generic_string();
				std::filesystem::path PackageRelative = Relative;
				PackageRelative.replace_extension();
				if (FileEc || Relative.is_absolute() || RelativeString.starts_with("../")
					|| !FPackagePath::TryCreate(
						Mount.VirtualRoot + PackageRelative.generic_string(), DiskPath))
				{
					Result.Errors.push_back(Error(EAssetRegistryError::InvalidPath,
						{.Reason = EAssetRegistryFailure::MapPathFailed, .Path = It->path().generic_string(), .SystemError = FileEc}));
					++Result.Stats.Failed;
					continue;
				}
				const std::string Identity = MakeRegistryIdentity(
					Mount.VirtualRoot, RelativeString);
				if (CachedEntries.contains(Identity)) SeenCachedIdentities.insert(Identity);
				const auto LastWriteTime = It->last_write_time(FileEc);
				const auto FileSize = It->file_size(FileEc);
				if (FileEc)
				{
					Result.Errors.push_back(Error(EAssetRegistryError::IoError,
						{.Reason = EAssetRegistryFailure::FingerprintFailed, .Path = It->path().generic_string(), .SystemError = FileEc}));
					++Result.Stats.Failed;
					continue;
				}
				const int64 LastWriteTimeTicks = FileTime::ToStableTicks(LastWriteTime);
				FAssetPackageHeader Header;
				const auto CachedIt = CachedEntries.find(Identity);
				if (Mode == EAssetRegistryScanMode::Incremental
					&& CachedIt != CachedEntries.end()
					&& CachedIt->second.FileSize == FileSize
					&& CachedIt->second.LastWriteTimeTicks == LastWriteTimeTicks)
				{
					const auto& Cached = CachedIt->second;
					if (!MatchesPackageExtension(It->path(), Cached.PackageFlags)
						|| !ValidateMapExports(Cached.PackageFlags, Cached.TopLevelAssets).value_or(true))
					{
						Result.Errors.push_back(Error(EAssetRegistryError::CorruptFile,
							{.Reason = EAssetRegistryFailure::InvalidHeaderAssets, .Path = It->path().generic_string()}));
						++Result.Stats.Failed;
						continue;
					}
					Header.TopLevelAssets = Cached.TopLevelAssets;
					Header.PackageFlags = Cached.PackageFlags;
					Header.FormatVersion = Cached.FormatVersion;
					Header.Dependencies = Cached.Dependencies;
					Header.SoftDependencies = Cached.SoftDependencies;
					Header.BuildDependencies = Cached.BuildDependencies;
					Header.SearchableNames = Cached.SearchableNames;
					Header.ObjectCount = Cached.ObjectCount;
					Header.BulkSegmentExtent = Cached.BulkSegmentExtent;
					Header.BulkSegmentDigest = Cached.BulkSegmentDigest;
					Header.SourceMetadata = Cached.SourceMetadata;
					++Result.Stats.Reused;
				}
				else
				{
					++Result.Stats.HeaderReadAttempts;
					FAssetRegistryResult ReadResult = ReadAssetPackageHeader(
						It->path().generic_string(), DiskPath, Header);
					Result.Stats.HeaderBytesRead += Header.BytesRead;
					Result.Stats.HeaderFileBytesRead += Header.FileBytesRead;
					if (!ReadResult)
					{
						ReadResult.Context.Path = It->path().generic_string();
						Result.Errors.push_back(std::move(ReadResult));
						++Result.Stats.Failed;
						continue;
					}
					Result.ReparsedPackages.push_back(DiskPath);
					++Result.Stats.Reparsed;
				}
				for (const auto& Asset : Header.TopLevelAssets)
					if (Asset.RedirectDestination.IsValid()) ++Result.Stats.Redirectors;
				if (Result.Assets.contains(DiskPath))
				{
					Result.Errors.push_back(Error(EAssetRegistryError::AlreadyExists,
						{.Reason = EAssetRegistryFailure::DuplicatePath, .Path = DiskPath.ToString()}));
					++Result.Stats.Failed;
					continue;
				}
				Result.CacheEntries.push_back(FRegistryCacheEntry{
					.MountRoot = Mount.VirtualRoot,
					.RelativePath = RelativeString,
					.TopLevelAssets = Header.TopLevelAssets,
					.PackageFlags = Header.PackageFlags,
					.FormatVersion = Header.FormatVersion,
					.Dependencies = Header.Dependencies,
					.SoftDependencies = Header.SoftDependencies,
					.BuildDependencies = Header.BuildDependencies,
					.SearchableNames = Header.SearchableNames,
					.ObjectCount = Header.ObjectCount,
					.BulkSegmentExtent = Header.BulkSegmentExtent,
					.BulkSegmentDigest = Header.BulkSegmentDigest,
					.SourceMetadata = Header.SourceMetadata,
					.FileSize = FileSize,
					.LastWriteTimeTicks = LastWriteTimeTicks});
				Result.Assets.emplace(DiskPath, FPackageData{
					.PackagePath = DiskPath,
					.PhysicalPath = It->path().generic_string(),
					.TopLevelAssets = std::move(Header.TopLevelAssets),
					.PackageFlags = Header.PackageFlags,
					.FormatVersion = Header.FormatVersion,
					.Dependencies = std::move(Header.Dependencies),
					.SoftDependencies = std::move(Header.SoftDependencies),
					.BuildDependencies = std::move(Header.BuildDependencies),
					.SearchableNames = std::move(Header.SearchableNames),
					.ObjectCount = Header.ObjectCount,
					.BulkSegmentExtent = Header.BulkSegmentExtent,
					.BulkSegmentDigest = Header.BulkSegmentDigest,
					.SourceMetadata = Header.SourceMetadata,
					.FileSize = FileSize,
					.LastWriteTime = LastWriteTime,
					.LastWriteTimeTicks = LastWriteTimeTicks});
			}
			if (Ec)
			{
				Result.Errors.push_back(Error(EAssetRegistryError::IoError,
					{.Reason = EAssetRegistryFailure::EnumerationFailed, .Path = Mount.VirtualRoot, .SystemError = Ec}));
				++Result.Stats.Failed;
			}
		}
		if (bCacheLoaded)
			Result.Stats.Removed = CachedEntries.size() - SeenCachedIdentities.size();
		OutCandidate = std::move(Result);
	}
}
