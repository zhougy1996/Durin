#include "AssetPackageSaveInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetLiveLoadGuard.h"
#include "AssetRuntimeStateInternal.h"
#include "Asset/PackageVersionPolicy.h"
#include "Misc/MountPaths.h"
#include "Asset/Load.h"
#include "AssetRegistry/RegistryResult.h"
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
			.FormatVersion = Header.FormatVersion,
			.Dependencies = Header.Dependencies,
			.SoftDependencies = Header.SoftDependencies,
			.BuildDependencies = Header.BuildDependencies,
			.SearchableNames = Header.SearchableNames,
			.ObjectCount = Header.ObjectCount,
			.BulkSegmentExtent = Header.BulkSegmentExtent,
			.BulkSegmentDigest = Header.BulkSegmentDigest,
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

		auto ValidatePackageWriteAdmission(const FPackagePath& Path) -> FSavePackageResult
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

		auto ValidateSaveVersion(
			const FPackagePath& Path) -> FSavePackageResult
		{
			const FPackageCatalogEntry Existing = Durin::FindPackageExact(Path);
			if (!Existing || ObjectPackage::IsSupportedPackageReaderVersion(Existing->FormatVersion))
				return {};
			return Error(PackageReadErrors::UnsupportedVersion, std::format(
					"Package {} uses unsupported DAST v{} while ordinary saves write DAST v{}.",
					Path.ToString(),
					Existing->FormatVersion,
					OrdinaryAssetPackageWriterVersion));
		}

	}

	auto ValidatePackageSaveAdmission(const FPackagePath& Path) -> FSavePackageResult
	{
		if (auto Result = ValidatePackageWriteAdmission(Path); !Result) return Result;
		return ValidateSaveVersion(Path);
	}

	auto ValidateAssetCommit(DPackage* Package, const FAssetPackageHeader& Header,
		const FPackageSaveCommitContext& Context) -> FSavePackageResult
	{
		const auto& Path = Header.PackagePath;
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("save", ""); !Guard) return {.Error = std::move(Guard.error())};
		if (FAssetRuntimeState::Get().GetRuntimeConfiguration().IsCooked())
			return Error(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved.");
		if (auto Admission = ValidatePackageSaveAdmission(Path); !Admission) return Admission;
		if (Package->GetPackagePathIdentity() != Path)
			return Error(AssetWriteErrors::StaleData, "Package changed during save preparation.");
		if (Context.Fault)
			for (auto Phase : {Testing::EPackageSaveFaultPoint::CreateDirectories, Testing::EPackageSaveFaultPoint::PublishCompanion,
				Testing::EPackageSaveFaultPoint::StagePackage, Testing::EPackageSaveFaultPoint::PublishPackage})
				if ((Phase != Testing::EPackageSaveFaultPoint::PublishCompanion || Header.BulkSegmentExtent)
					&& Context.Fault(Phase, Context.PackageIndex)) return Error(AssetWriteErrors::IoError, "Injected save publication failure.");
		return {};
	}
	auto PublishSavedPackage(DPackage* Package, const FAssetPackageHeader& Header, const std::filesystem::path& Destination,
		const FPackageSaveCommitContext& Context, const FAssetRegistryPublication& Expected,
		const FFilePublicationStamp& Stamp, FSavePackageResult& Result) -> void
	{
		const auto& Path = Header.PackagePath;
		std::optional<UnifiedError::FError> Error;
		try
		{
			if (Context.Fault && Context.Fault(Testing::EPackageSaveFaultPoint::PublishRegistry, Context.PackageIndex))
				Error.emplace(AssetWriteErrors::StaleData, "Injected Registry publication failure.");
			else if (auto Published = AssetsSaved({BuildSavedAssetMetadata(Header, Destination, Stamp.Size, Stamp.Time)}, Expected); !Published)
				Error = Durin::ToError(Published);
		}
		catch (const std::exception& Exception)
		{
			Error.emplace(AssetWriteErrors::IoError, Exception.what());
		}
		if (FindResidentPackage(Path) == Package) Package->MarkAsPublished();
		if (Error)
		{
			FenceAssetRegistryProjection(std::span(&Path, 1));
			Result.RegistryState = EPackageRegistryState::Pending;
			if (Result.Error) Error->PushContext("finalize error", Result.Error->ToString());
			Result.Error = std::move(Error);
		}
		else Result.RegistryState = EPackageRegistryState::Published;
	}
	auto CommitPreparedPackageSave(const FPreparedPackageSave& Prepared, const FPackageSaveCommitContext& Context,
		const FAssetRegistryPublication& Expected) -> FSavePackageResult
	{
		auto* Package = Prepared.Package.Get();
		if (auto Result = ValidateAssetCommit(Package, Prepared.Header, Context); !Result) return Result;
		auto Verified = PackageSavePrivate::CommitAndInspect(*Prepared.Write, Prepared.Destination);
		if (!Verified.Write) return std::move(Verified.Write);
		if (Prepared.bClearDirtyOnCommit) Package->ClearDirty();
		OnPackageSaved().Broadcast(*Package);
		auto Result = Prepared.Write->Finalize();
		PublishSavedPackage(Package, Prepared.Header, Prepared.Destination, Context, Expected, Verified.Stamp, Result);
		if (FindResidentPackage(Prepared.Header.PackagePath) == Package)
			Package->RecordDiskExports(Prepared.DiskExports, Prepared.MainDigest);
		return Result;
	}
}
