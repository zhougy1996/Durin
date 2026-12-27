#include "AssetPackageSaveInternal.h"
#include "Profiling/Profiling.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Misc/MountPaths.h"
#include "Asset/Load.h"
#include "AssetRegistry/Publication.h"
#include "DObject/Package.h"
#include "Misc/FileTime.h"

namespace Durin::AssetPrivate
{
	auto BuildSavedAssetMetadata(const FAssetPackageHeader& Header,
		const std::filesystem::path& Destination, uintmax_t FileSize,
		std::filesystem::file_time_type LastWriteTime) -> FPackageData
	{
		// The captured file describes the saved revision, even if live objects change.
		return {
			.PackagePath = Header.PackagePath,
			.PhysicalPath = Destination.generic_string(),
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
			.LastWriteTime = LastWriteTime,
			.LastWriteTimeTicks = FileTime::ToStableTicks(LastWriteTime)};
	}

	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> FSavePackageResult
		{
			return {.Error = UnifiedError::FError{Id, std::move(Message)}};
		}
	}

	auto ValidatePackageSaveAdmission(const FPackagePath& Path) -> FSavePackageResult
	{
		if (IsPackageLoading(Path)) return Error(AssetLoadErrors::InUse, "An incomplete package cannot be saved.");
		const auto Mount =
			FMountPaths::FindMountForVirtualPath(Path.GetView());
		if (!Mount)
			return Error(AssetLoadErrors::InvalidPath,
				std::format("Package {} does not use a registered content mount.",
					Path.ToString()));
		if (!Mount->Mount->bContentWritable)
			return Error(UnifiedError::FErrorId{"AssetMutation", "ReadOnlyMode"},
				std::format("Content mount {} is read-only.",
					Mount->Mount->VirtualRoot));
		return {};
	}

	auto PublishSavedPackage(DPackage* Package, const FAssetPackageHeader& Header,
		const std::filesystem::path& Destination, const FFilePublicationStamp& Stamp) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Catalog");
		std::vector<FPackageData> Saved;
		Saved.push_back(BuildSavedAssetMetadata(Header, Destination, Stamp.Size, Stamp.Time));
		AssetsSaved(std::move(Saved));
		if (Package && FindResidentPackage(Header.PackagePath) == Package) Package->MarkAsPublished();
	}
}
