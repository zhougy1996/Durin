#include "Misc/MountPaths.h"
#include "Misc/PackageFilePath.h"
#include "Import/AssetDestinationValidation.h"

#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "DObject/Package.h"

namespace Durin
{
	namespace
	{
		auto QueryAssetDestinationOccupancy(const FPackagePath& AssetPath) -> FAssetDestinationOccupancy
		{
			const FPackageCatalogEntry Entry = FindPackageExact(AssetPath);
			DPackage* ResidentPackage = FindResidentPackage(AssetPath);
			return {
				.bRegistryAssetExists = Entry.Succeeded(),
				.bResidentPackageExists = ResidentPackage != nullptr,
				.bResidentPackageNewlyCreated =
					ResidentPackage && ResidentPackage->IsNewlyCreated(),
				.OccupantKind = !Entry
					? EAssetDestinationOccupantKind::None
					: (!Entry->TopLevelAssets.empty() && std::ranges::all_of(Entry->TopLevelAssets, &FAssetData::IsRedirector))
						? EAssetDestinationOccupantKind::Redirector
						: EAssetDestinationOccupantKind::Asset,
				.RedirectDestination = Entry
					? Entry->TopLevelAssets.size() == 1
						? Entry->TopLevelAssets.front().RedirectDestination.GetPackagePath() : FPackagePath{}
					: FPackagePath{}
			};
		}
	} // namespace

	auto FormatAssetDestinationValidation(const FAssetDestinationValidation& Result) -> std::string
	{
		switch (Result.Error)
		{
		case EAssetDestinationError::None: return {};
		case EAssetDestinationError::Path: return Result.PathCause ? ToString(*Result.PathCause) : "Invalid asset destination path.";
		case EAssetDestinationError::Mount: return "Choose a destination inside a package-enabled mount.";
		case EAssetDestinationError::FileConflict: return "Both .dasset and .dmap exist for the same package.";
		case EAssetDestinationError::FileAccess: return "Cannot inspect the destination package files.";
		case EAssetDestinationError::ReadOnly: return "Choose a destination inside a content-writable mount.";
		case EAssetDestinationError::RegistryAsset: return "An asset already exists at this path. Choose another destination or delete the existing asset first.";
		case EAssetDestinationError::UnsavedPackage: return "A newly created unsaved package already uses this path. Save or explicitly discard it before reusing the destination.";
		case EAssetDestinationError::ResidentPackage: return "A resident package already uses this path. Close it or choose another destination.";
		case EAssetDestinationError::Redirector: return Result.RedirectDestination.IsValid()
			? std::format("A redirector already occupies this path and points to {}. Run Fix Up Redirectors or choose another destination.", Result.RedirectDestination.ToString())
			: "A redirector already occupies this path. Repair or Fix Up the redirector before reusing the destination.";
		}
		return {};
	}

	auto FAssetDestinationValidation::CheckNewPackage() const -> std::expected<void, std::string>
	{
		if (!*this) return std::unexpected(FormatAssetDestinationValidation(*this));
		std::error_code Error;
		if (bPackageFileExists || std::filesystem::exists(PackageFiles::Bulk(PhysicalPath), Error))
			return std::unexpected("The destination already has package files.");
		if (Error) return std::unexpected("Cannot inspect the destination companion: " + Error.message());
		return {};
	}

	auto InspectAssetDestination(
		std::string_view VirtualPath,
		FAssetDestinationOccupancyQuery OccupancyQuery
	) -> FAssetDestinationValidation
	{
		FAssetDestinationValidation Result{.RequestedPath = std::string(VirtualPath)};
		const auto PathValidation = FPackagePath::TryCreateWithDiagnostic(VirtualPath, Result.AssetPath);
		Result.bAssetPathValid = PathValidation.has_value();
		if (!PathValidation)
		{
			Result.Error = EAssetDestinationError::Path;
			Result.PathCause = PathValidation.error();
		}
		if (!Result.bAssetPathValid) return Result;

		const auto Resolved =
			FMountPaths::ResolveAssetPath(Result.AssetPath.GetView());
		Result.Mount = Resolved ? Resolved->Mount : Resolved.error().Mount;
		if (!Resolved)
		{
			Result.Error = EAssetDestinationError::Mount;
			Result.MountCause = Resolved.error().Code;
			return Result;
		}

		Result.bMountedDestination = true;
		Result.bContentWritable = Result.Mount->bContentWritable;
		const auto File = PackageFiles::FindExisting(Resolved->PhysicalPath);
		if (!File && File.error() != std::errc::no_such_file_or_directory)
		{
			Result.Error = File.error() == std::errc::file_exists
				? EAssetDestinationError::FileConflict : EAssetDestinationError::FileAccess;
			return Result;
		}
		Result.bPackageFileExists = File.has_value();
		Result.PhysicalPath = File ? *File : PackageFiles::Destination(Resolved->PhysicalPath);
		if (!Result.bContentWritable)
		{
			Result.Error = EAssetDestinationError::ReadOnly;
			return Result;
		}
		const FAssetDestinationOccupancy Occupancy =
			(OccupancyQuery != nullptr ? OccupancyQuery : QueryAssetDestinationOccupancy)(Result.AssetPath);
		Result.bRegistryAssetExists = Occupancy.bRegistryAssetExists;
		Result.bResidentPackageExists = Occupancy.bResidentPackageExists;
		Result.bResidentPackageNewlyCreated =
			Occupancy.bResidentPackageNewlyCreated;
		Result.OccupantKind = Occupancy.OccupantKind;
		Result.RedirectDestination = Occupancy.RedirectDestination;
		if (Result.bRegistryAssetExists
			&& Result.OccupantKind == EAssetDestinationOccupantKind::Redirector)
			Result.Error = EAssetDestinationError::Redirector;
		else if (Result.bRegistryAssetExists)
			Result.Error = EAssetDestinationError::RegistryAsset;
		else if (Result.bResidentPackageNewlyCreated)
			Result.Error = EAssetDestinationError::UnsavedPackage;
		else if (Result.bResidentPackageExists)
			Result.Error = EAssetDestinationError::ResidentPackage;
		return Result;
	}

	auto ClassifyAssetDestination(
		const std::filesystem::path& PhysicalPath,
		FAssetDestinationOccupancyQuery OccupancyQuery
	) -> FAssetDestinationValidation
	{
		const auto Classified =
			FMountPaths::ClassifyAssetPath(PhysicalPath);
		if (!Classified)
		{
			FAssetDestinationValidation Result;
			Result.Error = EAssetDestinationError::Mount;
			Result.RequestedPath = PhysicalPath.generic_string();
			Result.MountCause = Classified.error().Code;
			return Result;
		}

		std::filesystem::path VirtualPath(Classified->NormalizedVirtualPath);
		VirtualPath.replace_extension();
		return InspectAssetDestination(VirtualPath.generic_string(), OccupancyQuery);
	}

	auto FormatContentDirectoryValidation(const FContentDirectoryValidation& Result) -> std::string
	{
		switch (Result.Error)
		{
		case EContentDirectoryError::None: return {};
		case EContentDirectoryError::Path: return Result.PathCause ? ToString(*Result.PathCause) : "Invalid content directory path.";
		case EContentDirectoryError::Mount: return "Choose a directory inside a package-enabled mount.";
		case EContentDirectoryError::ReadOnly: return "Choose a directory inside a content-writable mount.";
		}
		return {};
	}

	auto InspectContentDirectory(std::string_view VirtualPath)
		-> FContentDirectoryValidation
	{
		FContentDirectoryValidation Result{.RequestedPath = std::string(VirtualPath)};
		const auto PathValidation = FPackagePath::TryCreateWithDiagnostic(VirtualPath, Result.DirectoryPath);
		Result.bDirectoryPathValid = PathValidation.has_value();
		if (!PathValidation)
		{
			Result.Error = EContentDirectoryError::Path;
			Result.PathCause = PathValidation.error();
		}
		if (!Result.bDirectoryPathValid) return Result;

		const auto Resolved =
			FMountPaths::ResolveAssetPath(Result.DirectoryPath.GetView());
		Result.Mount = Resolved ? Resolved->Mount : Resolved.error().Mount;
		if (!Resolved)
		{
			Result.Error = EContentDirectoryError::Mount;
			Result.MountCause = Resolved.error().Code;
			return Result;
		}

		Result.bMountedDestination = true;
		Result.bContentWritable = Result.Mount->bContentWritable;
		Result.PhysicalPath = Resolved->PhysicalPath;
		if (!Result.bContentWritable)
			Result.Error = EContentDirectoryError::ReadOnly;
		return Result;
	}

	auto ClassifyContentDirectory(const std::filesystem::path& PhysicalPath)
		-> FContentDirectoryValidation
	{
		const auto Classified =
			FMountPaths::ClassifyAssetPath(PhysicalPath);
		if (!Classified)
		{
			FContentDirectoryValidation Result;
			Result.Error = EContentDirectoryError::Mount;
			Result.RequestedPath = PhysicalPath.generic_string();
			Result.MountCause = Classified.error().Code;
			return Result;
		}
		return InspectContentDirectory(Classified->NormalizedVirtualPath);
	}
} // namespace Durin
