#include "Asset/RegistryOperations.h"
#include "Misc/PackageFilePath.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/Scan.h"
#include "AssetRegistryOperationsInternal.h"
#include "AssetRegistry/RegistryResult.h"

#include "DObject/Class.h"
#include "Misc/FilePublication.h"
#include "Misc/FileTime.h"
#include "Misc/MountPaths.h"

namespace Durin
{
	namespace
	{
		auto ValidateLoadedAssetClass(std::string_view Name, const DClass* Expected,
			bool bTopLevel) -> EAssetPathResolveState
		{
			const DClass* Class = FindClassByQualifiedName(FName(Name));
			if (!Class) return EAssetPathResolveState::UnknownTargetClass;
			return Expected && bTopLevel && !Class->IsChildOf(Expected)
				? EAssetPathResolveState::RedirectTypeMismatch : EAssetPathResolveState::Resolved;
		}

		auto ValidateAdmission(const FAssetCatalogSnapshot& Snapshot,
			std::span<const FPackagePath> Paths) -> std::expected<void, Durin::UnifiedError::FError>
		{
			const auto Admission = ValidateAssetRegistryParticipants(Snapshot, Paths);
			if (Admission) return {};
			return std::unexpected(Durin::UnifiedError::FError{Admission.State == EAssetRegistryAdmissionState::ProjectionPending ? AssetLoadErrors::ProjectionPending : AssetLoadErrors::StaleData, std::format("Registry participant admission failed: {}", Admission.FailedParticipant.GetView())});
		}
	}

	auto ResolvePackagePathForOperation(const FPackagePath& Path,
		const FAssetPathResolveOptions& Options) -> FPackagePathResolveResult
	{
		auto Result = ResolvePackagePath(Path);
		if (Result && Result.FinalPackageData)
		{
			const auto& Assets = Result.FinalPackageData->TopLevelAssets;
			if (Assets.size() == 1)
				Result.State = ValidateLoadedAssetClass(Assets.front().AssetClassName, Options.ExpectedClass, true);
			else if (Options.ExpectedClass) Result.State = EAssetPathResolveState::RedirectTypeMismatch;
		}
		return Result;
	}

	auto ResolveAssetObjectPathForOperation(const FSoftObjectPath& Path,
		const FAssetPathResolveOptions& Options) -> FObjectPathResolveResult
	{
		auto Result = ResolveAssetObjectPath(Path);
		if (Result && Result.FinalAssetData)
			Result.State = ValidateLoadedAssetClass(Result.FinalAssetData->AssetClassName,
				Options.ExpectedClass, Result.FinalPath.IsTopLevelAsset());
		return Result;
	}

	auto ValidateResolvedAssetForOperation(const FAssetCatalogSnapshot& Snapshot,
		const FPackagePathResolveResult& Resolution, const DClass* ExpectedClass) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Resolution) return std::unexpected(AssetPathResolutionError(Resolution));
		std::vector<FPackagePath> Paths = Resolution.RedirectChain;
		Paths.push_back(Resolution.RequestedPath);
		Paths.push_back(Resolution.FinalPath);
		if (auto Admission = ValidateAdmission(Snapshot, Paths); !Admission) return Admission;
		auto Checked = Resolution;
		const auto& Assets = Checked.FinalPackageData->TopLevelAssets;
		if (Assets.size() == 1)
			Checked.State = ValidateLoadedAssetClass(Assets.front().AssetClassName, ExpectedClass, true);
		else if (ExpectedClass) Checked.State = EAssetPathResolveState::RedirectTypeMismatch;
		if (!Checked) return std::unexpected(AssetPathResolutionError(Checked));
		return {};
	}

	auto ValidateResolvedAssetForOperation(const FAssetCatalogSnapshot& Snapshot,
		const FObjectPathResolveResult& Resolution, const DClass* ExpectedClass) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Resolution) return std::unexpected(AssetPathResolutionError(Resolution));
		std::vector<FPackagePath> Paths{Resolution.RequestedPath.GetPackagePath(), Resolution.FinalPath.GetPackagePath()};
		for (const auto& Alias : Resolution.RedirectChain) Paths.push_back(Alias.GetPackagePath());
		if (auto Admission = ValidateAdmission(Snapshot, Paths); !Admission) return Admission;
		auto Checked = Resolution;
		Checked.State = ValidateLoadedAssetClass(Checked.FinalAssetData->AssetClassName,
			ExpectedClass, Checked.FinalPath.IsTopLevelAsset());
		if (!Checked) return std::unexpected(AssetPathResolutionError(Checked));
		return {};
	}

	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError>
		{
			return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)});
		}
	} // namespace

	auto RefreshSavedPackages(
		std::span<const FPackagePath> Paths) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (Paths.empty()) return {};
		std::unordered_set<FPackagePath> Requested;
		for (const auto& Path : Paths)
			if (!Path.IsValid() || !Requested.insert(Path).second)
				return Error(AssetLoadErrors::InvalidPath, "Projection reconcile contains an invalid or duplicate path.");
		FAssetRegistryDelta Delta{.ExpectedRevision = GetAssetCatalogRevision()};
		const auto Current = TryCaptureAssetPackagesAtRevision(Requested, Delta.ExpectedRevision);
		if (!Current) return Error(AssetLoadErrors::StaleData, "The catalog changed before reconciliation.");
		for (const auto& Path : Paths)
		{
			const auto Resolved = FMountPaths::ResolveAssetPath(Path.GetView(), EMountPathExistence::AllowMissing);
			if (!Resolved) return Error(AssetLoadErrors::InvalidPath, ToString(Resolved.error()));
			const auto File = PackageFiles::FindExisting(Resolved->PhysicalPath);
			Delta.ReferenceInvalidations.push_back(Path);
			if (!File)
			{
				if (File.error() != std::errc::no_such_file_or_directory)
					return Error(AssetLoadErrors::InvalidPath, Path.ToString() + ": " + File.error().message());
				if (Current->contains(Path)) Delta.Removes.push_back(Path);
				continue;
			}
			const auto PhysicalPath = File->generic_string();
			FFilePublicationStamp Stamp;
			std::optional<FFileSystemError> InspectionError;
			if (!FFilePublicationStamp::Inspect(PhysicalPath, Stamp, &InspectionError))
				return std::unexpected(ToError(*InspectionError));
			if (!Stamp.Exists)
			{
				if (Current->contains(Path)) Delta.Removes.push_back(Path);
				continue;
			}
			FAssetPackageHeader Header;
			if (FAssetRegistryResult HeaderResult = ReadAssetPackageHeader(
				PhysicalPath, Path, Header); !HeaderResult)
				return std::unexpected(Durin::ToError(HeaderResult));
			FPackageData Data{
				.PackagePath = Path,
				.PhysicalPath = PhysicalPath,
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
				.FileSize = Stamp.Size,
				.LastWriteTime = Stamp.Time,
				.LastWriteTimeTicks = FileTime::ToStableTicks(Stamp.Time)};
			if (Current->contains(Path)) Delta.Replaces.push_back(std::move(Data));
			else Delta.Adds.push_back(std::move(Data));
		}
		if (auto Published = PublishAssetRegistryDelta(std::move(Delta)); !Published) return std::unexpected(Durin::ToError(Published));
		return {};
	}
} // namespace Durin
