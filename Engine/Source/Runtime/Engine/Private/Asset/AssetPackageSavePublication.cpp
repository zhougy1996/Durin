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

	auto ToSavePackageResult(FPackageWriteResult Result) -> FSavePackageResult
	{
		FSavePackageResult Out{.Error = std::move(Result.Error)};
		// File diagnostics remain owned by the physical package writer.
		if (!Result)
			for (const auto& File : Result.AffectedFiles)
				DURIN_ERROR("Affected package file: {}", File.string());
		if (Result.State == EPackageWriteState::PartiallyWritten)
			Out.Effect = ESavePackageEffect::PartiallyWritten;
		if (Result.State == EPackageWriteState::RecoveryRequired
			|| (!Result && Result.State == EPackageWriteState::Committed))
			Out.Effect = ESavePackageEffect::ContentUncertain;
		for (const auto& File : Result.RecoveryFiles)
			if (Out.Error) Out.Error->PushContext("retained package backup", File.generic_string());
		return Out;
	}
	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }

		auto ValidatePackageWriteAdmission(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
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
			const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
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

	auto ValidatePackageSaveAdmission(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
	{
		if (auto Result = ValidatePackageWriteAdmission(Path); !Result) return Result;
		return ValidateSaveVersion(Path);
	}

	auto ValidateAssetCommit(DPackage* Package, const FAssetPackageHeader& Header,
		const FPackageSaveCommitContext& Context) -> std::optional<UnifiedError::FError>
	{
		const auto& Path = Header.PackagePath;
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("save", ""); !Guard) return std::move(Guard.error());
		if (FAssetRuntimeState::Get().GetRuntimeConfiguration().IsCooked())
			return UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved."};
		if (auto Admission = ValidatePackageSaveAdmission(Path); !Admission) return std::move(Admission.error());
		if (Package->GetPackagePathIdentity() != Path)
			return UnifiedError::FError{AssetWriteErrors::StaleData, "Package changed during save preparation."};
		if (Context.Fault)
			for (auto Phase : {Testing::EPackageSaveFaultPoint::CreateDirectories, Testing::EPackageSaveFaultPoint::PublishCompanion,
				Testing::EPackageSaveFaultPoint::StagePackage, Testing::EPackageSaveFaultPoint::PublishPackage})
				if ((Phase != Testing::EPackageSaveFaultPoint::PublishCompanion || Header.BulkSegmentExtent)
					&& Context.Fault(Phase, Context.PackageIndex)) return UnifiedError::FError{AssetWriteErrors::IoError, "Injected save publication failure."};
		return {};
	}
	auto PublishSavedPackage(DPackage* Package, const FAssetPackageHeader& Header, const std::filesystem::path& Destination,
		const FPackageSaveCommitContext& Context, const FAssetRegistryPublication& Expected,
		const FFilePublicationStamp& Stamp) -> FSavePackageResult
	{
		const auto& Path = Header.PackagePath;
		const bool Inject = Context.Fault && Context.Fault(Testing::EPackageSaveFaultPoint::PublishRegistry, Context.PackageIndex);
		FSavePackageResult RegistryResult;
		if (Inject) RegistryResult.Error.emplace(AssetWriteErrors::StaleData, "Injected Registry publication failure.");
		else if (auto Published = AssetsSaved({BuildSavedAssetMetadata(Header, Destination, Stamp.Size, Stamp.Time)}, Expected); !Published)
			RegistryResult.Error = Durin::ToError(Published);
		if (FindResidentPackage(Path) == Package) Package->MarkAsPublished();
		if (!RegistryResult)
		{
			FenceAssetRegistryProjection(std::span(&Path, 1));
			RegistryResult.Effect = ESavePackageEffect::ContentCommittedProjectionPending;
		}
		return RegistryResult;
	}
	auto FinishAssetPublication(FSavePackageResult RegistryResult, FPackageWriteResult Physical) -> FSavePackageResult
	{
		auto Finalized = ToSavePackageResult(std::move(Physical));
		if (RegistryResult) return Finalized;
		if (Finalized.Error) RegistryResult.Error->PushContext("finalize error", Finalized.Error->ToString());
		return RegistryResult;
	}
	auto CommitPreparedPackageSave(const FPreparedPackageSave& Prepared, const FPackageSaveCommitContext& Context,
		const FAssetRegistryPublication& Expected) -> FSavePackageResult
	{
		auto* Package = Prepared.Package.Get();
		if (auto Error = ValidateAssetCommit(Package, Prepared.Header, Context)) return {.Error = std::move(Error)};
		auto Verified = PackageSavePrivate::CommitAndInspect(*Prepared.Write, Prepared.Destination);
		if (!Verified.Write) return ToSavePackageResult(std::move(Verified.Write));
		if (Prepared.bClearDirtyOnCommit) Package->ClearDirty();
		OnPackageSaved().Broadcast(*Package);
		auto Registry = PublishSavedPackage(Package, Prepared.Header, Prepared.Destination, Context, Expected, Verified.Stamp);
		if (FindResidentPackage(Prepared.Header.PackagePath) == Package)
			Package->RecordDiskExports(Prepared.DiskExports, Prepared.MainDigest);
		return FinishAssetPublication(std::move(Registry), Prepared.Write->Finalize());
	}
}
