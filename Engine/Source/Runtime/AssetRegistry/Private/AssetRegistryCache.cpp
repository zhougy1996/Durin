#include "DObject/AssetManagementSerialization.h"
#include "Misc/PackageFilePath.h"
#include "AssetRegistryCacheInternal.h"
#include "DObject/PackageFormat.h"

#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::AssetPrivate
{
	namespace
	{
		constexpr uint32 AssetRegistryMagic = 0x47455241; // AREG
		constexpr uint32 AssetRegistrySchemaVersion = 12;
		constexpr uint64 MaximumRegistryEntries = 1000000;
		constexpr uint32 MaximumRegistryDependencies = 100000;

		auto IsValidRegistryCacheHeader(
			const FRegistryCacheEntry& Entry) -> bool
		{
			const auto PathsCanonical = [](const std::vector<FPackagePath>& Paths)
			{
				return std::ranges::is_sorted(Paths, [](const FPackagePath& A, const FPackagePath& B)
					{ return A.GetView() < B.GetView(); })
					&& std::adjacent_find(Paths.begin(), Paths.end()) == Paths.end();
			};
			if (Entry.ObjectCount == 0 || Entry.TopLevelAssets.empty()
				|| !std::ranges::is_sorted(Entry.TopLevelAssets,
					[](const FAssetData& A, const FAssetData& B) {
						return A.AssetPath < B.AssetPath;
					})
				|| std::adjacent_find(Entry.TopLevelAssets.begin(), Entry.TopLevelAssets.end(),
					[](const FAssetData& A, const FAssetData& B) {
						return A.AssetPath == B.AssetPath;
					}) != Entry.TopLevelAssets.end()
				|| !PathsCanonical(Entry.Dependencies)
				|| !PathsCanonical(Entry.SoftDependencies)
				|| !PathsCanonical(Entry.BuildDependencies)
				|| !std::ranges::is_sorted(Entry.SearchableNames)
				|| std::adjacent_find(Entry.SearchableNames.begin(), Entry.SearchableNames.end())
					!= Entry.SearchableNames.end()) return false;
			std::filesystem::path Relative(Entry.RelativePath);
			Relative.replace_extension();
			FPackagePath PackagePath;
			return FPackagePath::TryCreate(Entry.MountRoot + Relative.generic_string(), PackagePath)
				&& ArePackageAssetsValid(Entry.TopLevelAssets, PackagePath,
					Entry.ObjectCount, Entry.Dependencies);
		}
	}


	auto RegistryCachePath() -> std::filesystem::path
	{
		return std::filesystem::path(FPaths::DerivedDataCacheDir()) / "AssetRegistry" / "Registry.bin";
	}

	auto GetMountManifest() -> std::vector<std::string>
		{
			std::vector<std::string> Roots;
			for (const FMountPoint& Mount : FMountPaths::GetRegisteredMountPoints())
				if (Mount.bAutoScan) Roots.push_back(Mount.VirtualRoot);
		std::ranges::sort(Roots);
		Roots.erase(std::unique(Roots.begin(), Roots.end()), Roots.end());
		return Roots;
	}

	auto MakeRegistryIdentity(std::string_view MountRoot, std::string_view RelativePath) -> std::string
	{
		return std::format("{}\n{}", MountRoot, RelativePath);
	}

	auto LoadRegistryCache(const std::vector<std::string>& ExpectedMounts,
		std::unordered_map<std::string, FRegistryCacheEntry>& OutEntries, std::string& OutWarning) -> bool
	{
		OutEntries.clear();
		const std::filesystem::path Path = RegistryCachePath();
		std::error_code Ec;
		if (!std::filesystem::exists(Path, Ec)) return false;
		const uintmax_t Size = std::filesystem::file_size(Path, Ec);
		if (Ec || Size > 256ull * 1024ull * 1024ull)
		{
			OutWarning = std::format("Ignoring invalid asset registry cache {}.", Path.generic_string());
			return false;
		}
		auto Bytes = FFileHelper::LoadFileToArray(Path);
		if (!Bytes)
		{
			OutWarning = Bytes.error().GetMessage();
			return false;
		}
		FMemoryReader Reader(*Bytes);
		uint32 MountCount = 0;
		if (!ReadAndValidateBinaryHeader(Reader, AssetRegistryMagic, AssetRegistrySchemaVersion, ObjectPackage::DastFormatVersion)
			|| !Reader.ReadInteger<uint32>(MountCount) || MountCount > MaximumRegistryEntries)
		{
			OutWarning = "Ignoring incompatible or corrupt asset registry cache header.";
			return false;
		}
		std::vector<std::string> Mounts;
		Mounts.reserve(MountCount);
		for (uint32 Index = 0; Index < MountCount; ++Index)
		{
			std::string Root;
			if (!Reader.ReadString(Root)) { OutWarning = "Ignoring truncated asset registry mount manifest."; return false; }
			Mounts.push_back(std::move(Root));
		}
		if (Mounts != ExpectedMounts)
		{
			OutWarning = "Ignoring asset registry cache because the mount manifest changed.";
			return false;
		}
		uint64 EntryCount = 0;
		if (!Reader.ReadInteger<uint64>(EntryCount) || EntryCount > MaximumRegistryEntries)
		{
			OutWarning = "Ignoring invalid asset registry cache entry count.";
			return false;
		}
		for (uint64 Index = 0; Index < EntryCount; ++Index)
		{
			FRegistryCacheEntry Entry;
			uint32 TopLevelAssetCount = 0;
			if (!Reader.ReadString(Entry.MountRoot) || !Reader.ReadString(Entry.RelativePath)
				|| !Reader.ReadInteger<uint32>(TopLevelAssetCount)
				|| TopLevelAssetCount > MaximumRegistryDependencies)
			{
				OutWarning = "Ignoring corrupt asset registry cache entry.";
				OutEntries.clear();
				return false;
			}
			for (uint32 AssetIndex = 0; AssetIndex < TopLevelAssetCount; ++AssetIndex)
			{
				std::string AssetPathString;
				std::string RedirectPathString;
				FAssetData Asset;
				if (!Reader.ReadString(AssetPathString)
					|| !Reader.ReadString(Asset.AssetClassName)
					|| !Reader.ReadString(RedirectPathString)
					|| !ReadAssetManagementMetadata(Reader, Asset.PrimaryAssetId, Asset.AssetBundleData)
					|| !ReadAssetRegistryTags(Reader, Asset.TagsAndValues)
					|| !FTopLevelAssetPath::TryCreate(AssetPathString, Asset.AssetPath)
					|| (!RedirectPathString.empty()
						&& (!FSoftObjectPath::TryCreateSerializedReference(RedirectPathString, Asset.RedirectDestination)
							|| Asset.RedirectDestination.IsPackage())))
				{
					OutWarning = "Ignoring invalid top-level asset metadata in asset registry cache.";
					OutEntries.clear();
					return false;
				}
				Entry.TopLevelAssets.push_back(std::move(Asset));
			}
			uint32 DependencyCount = 0;
			uint8 Flags = 0;
			if (!Reader.ReadInteger<uint8>(Flags) || (Flags & ~std::to_underlying(PersistentPackageFlags)) != 0
				|| !Reader.ReadInteger<uint32>(Entry.FormatVersion)
				|| !Reader.ReadInteger<uint32>(DependencyCount) || DependencyCount > MaximumRegistryDependencies)
			{
				OutWarning = "Ignoring corrupt asset registry cache entry.";
				OutEntries.clear();
				return false;
			}
			Entry.PackageFlags = static_cast<EPackageFlags>(Flags);
			Entry.Dependencies.reserve(DependencyCount);
			for (uint32 DependencyIndex = 0; DependencyIndex < DependencyCount; ++DependencyIndex)
			{
				std::string DependencyString;
				FPackagePath Dependency;
				if (!Reader.ReadString(DependencyString) || !FPackagePath::TryCreateSerializedReference(DependencyString, Dependency))
				{
					OutWarning = "Ignoring invalid dependency in asset registry cache.";
					OutEntries.clear();
					return false;
				}
				Entry.Dependencies.push_back(std::move(Dependency));
			}
			uint32 SoftCount = 0;
			if (!Reader.ReadInteger<uint32>(SoftCount) || SoftCount > MaximumRegistryDependencies)
			{
				OutWarning = "Ignoring invalid soft dependency count in asset registry cache.";
				OutEntries.clear();
				return false;
			}
			for (uint32 DependencyIndex = 0; DependencyIndex < SoftCount; ++DependencyIndex)
			{
				std::string DependencyString;
				FPackagePath Dependency;
				if (!Reader.ReadString(DependencyString) || !FPackagePath::TryCreateSerializedReference(DependencyString, Dependency))
				{
					OutWarning = "Ignoring invalid soft dependency in asset registry cache.";
					OutEntries.clear();
					return false;
				}
				Entry.SoftDependencies.push_back(std::move(Dependency));
			}
			uint32 BuildCount = 0;
			if (!Reader.ReadInteger<uint32>(BuildCount) || BuildCount > MaximumRegistryDependencies)
			{
				OutWarning = "Ignoring invalid build dependency count in asset registry cache.";
				OutEntries.clear();
				return false;
			}
			for (uint32 Index = 0; Index < BuildCount; ++Index)
			{
				std::string Name;
				FPackagePath Path;
				if (!Reader.ReadString(Name) || !FPackagePath::TryCreateSerializedReference(Name, Path))
				{
					OutWarning = "Ignoring invalid build dependency in asset registry cache.";
					OutEntries.clear();
					return false;
				}
				Entry.BuildDependencies.push_back(std::move(Path));
			}
			uint32 SearchableCount = 0;
			if (!Reader.ReadInteger<uint32>(SearchableCount) || SearchableCount > MaximumRegistryDependencies)
			{
				OutWarning = "Ignoring invalid searchable-name count in asset registry cache.";
				OutEntries.clear();
				return false;
			}
			for (uint32 SearchableIndex = 0; SearchableIndex < SearchableCount; ++SearchableIndex)
			{
				std::string Name;
				if (!Reader.ReadString(Name) || Name.empty())
				{
					OutWarning = "Ignoring invalid searchable name in asset registry cache.";
					OutEntries.clear();
					return false;
				}
				Entry.SearchableNames.push_back(std::move(Name));
			}
			auto& Source = Entry.SourceMetadata;
			auto ReadSource = [&]() {
				uint32 Count = 0;
				if (!Reader.ReadHash128(Source.SavedHash) || !Reader.ReadInteger<uint32>(Count) || Count > ObjectPackage::DastMaximumTableEntries) return false;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					std::string Name;
					if (!Reader.ReadString(Name) || Name.empty() || (Index && Name <= Source.ExportClasses.back())) return false;
					Source.ExportClasses.push_back(std::move(Name));
				}
				if (!Reader.ReadInteger<uint32>(Count) || Count > ObjectPackage::DastMaximumTableEntries) return false;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					FCustomVersion Version;
					if (!Reader.ReadGuid(Version.Guid) || !Version.Guid.IsValid() || !Reader.ReadInteger(Version.Version)
						|| Version.Version < 0 || (Index && Version.Guid <= Source.CustomVersions.back().Guid)) return false;
					Source.CustomVersions.push_back(Version);
				}
				return true;
			};
			if (!ReadSource() || !Reader.ReadInteger<uint64>(Entry.ObjectCount) || !Reader.ReadInteger<uint64>(Entry.BulkSegmentExtent)
				|| !Reader.ReadHash128(Entry.BulkSegmentDigest)
				|| ((Entry.BulkSegmentExtent == 0) != Entry.BulkSegmentDigest.IsZero())
				|| !Reader.ReadInteger<uint64>(Entry.FileSize) || !Reader.ReadInteger<int64>(Entry.LastWriteTimeTicks)
				|| Entry.FormatVersion != ObjectPackage::DastFormatVersion
				|| !std::ranges::binary_search(ExpectedMounts, Entry.MountRoot)
				|| std::filesystem::path(Entry.RelativePath).is_absolute()
				|| !PackageFiles::IsPackage(Entry.RelativePath)
				|| Entry.RelativePath.starts_with("../") || Entry.RelativePath.find("/../") != std::string::npos)
			{
				OutWarning = "Ignoring invalid asset registry cache identity.";
				OutEntries.clear();
				return false;
			}
			if (!IsValidRegistryCacheHeader(Entry))
			{
				OutWarning = "Ignoring corrupt redirect metadata in asset registry cache.";
				OutEntries.clear();
				return false;
			}
			const std::string Identity = MakeRegistryIdentity(Entry.MountRoot, Entry.RelativePath);
			if (!OutEntries.emplace(Identity, std::move(Entry)).second)
			{
				OutWarning = "Ignoring duplicate asset registry cache identity.";
				OutEntries.clear();
				return false;
			}
		}
		FXxHash128 Checksum;
		if (!Reader.ReadHash128(Checksum) || !Reader.IsAtEnd()
			|| Checksum != FXxHash128::HashBuffer(FByteView(*Bytes).first(Bytes->size() - 16)))
		{
			OutWarning = "Ignoring asset registry cache with invalid checksum.";
			OutEntries.clear();
			return false;
		}
		return true;
	}

	auto WriteRegistryCache(const std::vector<std::string>& Mounts, std::vector<FRegistryCacheEntry> Entries,
		std::string& OutWarning) -> bool
	{
		std::ranges::sort(Entries, [](const FRegistryCacheEntry& A, const FRegistryCacheEntry& B) {
			return std::tie(A.MountRoot, A.RelativePath) < std::tie(B.MountRoot, B.RelativePath);
		});
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage);
		WriteBinaryHeader(Writer, {AssetRegistryMagic, AssetRegistrySchemaVersion, ObjectPackage::DastFormatVersion});
		Writer.WriteInteger<uint32>(static_cast<uint32>(Mounts.size()));
		for (const std::string& Mount : Mounts) Writer.WriteString(Mount);
		Writer.WriteInteger<uint64>(Entries.size());
		for (const FRegistryCacheEntry& Entry : Entries)
		{
			Writer.WriteString(Entry.MountRoot);
			Writer.WriteString(Entry.RelativePath);
			Writer.WriteInteger<uint32>(static_cast<uint32>(Entry.TopLevelAssets.size()));
			for (const FAssetData& Asset : Entry.TopLevelAssets)
			{
				Writer.WriteString(Asset.AssetPath.ToString());
				Writer.WriteString(Asset.AssetClassName);
				Writer.WriteString(Asset.RedirectDestination.ToString());
				if (!WriteAssetManagementMetadata(Writer, Asset.PrimaryAssetId, Asset.AssetBundleData)
					|| !WriteAssetRegistryTags(Writer, Asset.TagsAndValues))
				{
					OutWarning = "Cannot encode asset management metadata for " + Asset.AssetPath.ToString();
					return false;
				}
			}
			Writer.WriteInteger<uint8>(std::to_underlying(Entry.PackageFlags));
			Writer.WriteInteger<uint32>(Entry.FormatVersion);
			Writer.WriteInteger<uint32>(static_cast<uint32>(Entry.Dependencies.size()));
			for (const FPackagePath& Dependency : Entry.Dependencies) Writer.WriteString(Dependency.GetView());
			Writer.WriteInteger<uint32>(static_cast<uint32>(Entry.SoftDependencies.size()));
			for (const FPackagePath& Dependency : Entry.SoftDependencies) Writer.WriteString(Dependency.GetView());
			Writer.WriteInteger<uint32>(static_cast<uint32>(Entry.BuildDependencies.size()));
			for (const FPackagePath& Dependency : Entry.BuildDependencies) Writer.WriteString(Dependency.GetView());
			Writer.WriteInteger<uint32>(static_cast<uint32>(Entry.SearchableNames.size()));
			for (const std::string& Name : Entry.SearchableNames) Writer.WriteString(Name);
			const auto& Source = Entry.SourceMetadata;
			Writer.WriteHash128(Source.SavedHash);
			Writer.WriteInteger<uint32>(static_cast<uint32>(Source.ExportClasses.size()));
			for (const auto& Name : Source.ExportClasses) Writer.WriteString(Name);
			Writer.WriteInteger<uint32>(static_cast<uint32>(Source.CustomVersions.size()));
			for (const auto& Version : Source.CustomVersions)
			{
				Writer.WriteGuid(Version.Guid);
				Writer.WriteInteger(Version.Version);
			}
			Writer.WriteInteger<uint64>(Entry.ObjectCount);
			Writer.WriteInteger<uint64>(Entry.BulkSegmentExtent);
			Writer.WriteHash128(Entry.BulkSegmentDigest);
			Writer.WriteInteger<uint64>(Entry.FileSize);
			Writer.WriteInteger<int64>(Entry.LastWriteTimeTicks);
		}
		Writer.WriteHash128(FXxHash128::HashBuffer(WriterStorage));
		if (Writer.IsError())
		{
			OutWarning = "Asset registry cache exceeds encoding limits.";
			return false;
		}
		if (auto FileError = FFileHelper::SaveArrayToFileAtomically(WriterStorage, RegistryCachePath()); !FileError)
		{
			OutWarning = FileError.error().GetMessage();
			return false;
		}
		return true;
	}

	auto BuildRegistryCacheEntries(FAssetPackageMap Assets,
		std::vector<FRegistryCacheEntry>& OutEntries, std::string& OutWarning) -> bool
	{
		OutEntries.clear();
		OutEntries.reserve(Assets.size());
		for (auto& [Path, Data] : Assets)
		{
			const auto Lookup =
				FMountPaths::FindMountForVirtualPath(Path.GetView());
			if (!Lookup || !Lookup->Mount->bAutoScan)
			{
				OutWarning = std::format("Could not persist asset registry entry {} because its mount is unavailable.", Path.ToString());
				OutEntries.clear();
				return false;
			}
			const std::string RelativeAssetPath = Lookup->RelativePath.generic_string();
			const std::string RelativeString = RelativeAssetPath + std::filesystem::path(Data.PhysicalPath).extension().generic_string();
			if (RelativeAssetPath.empty() || std::filesystem::path(RelativeString).is_absolute()
				|| RelativeString.starts_with("../") || RelativeString.find("/../") != std::string::npos)
			{
				OutWarning = std::format("Could not persist invalid asset registry path {}.", Path.ToString());
				OutEntries.clear();
				return false;
			}
			OutEntries.push_back(FRegistryCacheEntry{
				.MountRoot = Lookup->Mount->VirtualRoot,
				.RelativePath = RelativeString,
				.TopLevelAssets = std::move(Data.TopLevelAssets),
				.PackageFlags = Data.PackageFlags,
				.FormatVersion = Data.FormatVersion,
				.Dependencies = std::move(Data.Dependencies),
				.SoftDependencies = std::move(Data.SoftDependencies),
				.BuildDependencies = std::move(Data.BuildDependencies),
				.SearchableNames = std::move(Data.SearchableNames),
				.ObjectCount = Data.ObjectCount,
				.BulkSegmentExtent = Data.BulkSegmentExtent,
				.BulkSegmentDigest = Data.BulkSegmentDigest,
				.SourceMetadata = std::move(Data.SourceMetadata),
				.FileSize = Data.FileSize,
				.LastWriteTimeTicks = Data.LastWriteTimeTicks});
		}
		return true;
	}

}
