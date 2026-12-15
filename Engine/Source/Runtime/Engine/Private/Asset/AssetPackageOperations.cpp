#include "AssetLiveLoadGuard.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "Asset/RegistryOperations.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetMutationRegistryInternal.h"
#include "AssetPackageInspectionInternal.h"
#include "AssetRegistry/RegistryResult.h"
#include "AssetRegistry/Publication.h"
#include "Asset/PackageSerialization.h"
#include "AssetPackageCodec.h"
#include "AssetPackageLinker.h"
#include "AssetPackageSaveInternal.h"
#include "Asset/PackageVersionPolicy.h"
#include "Asset/PackageResource.h"
#include "DObject/DefaultDeltaPlan.h"

#include "DObject/Package.h"
#include "Misc/FileHelper.h"
#include "DObject/PackagePersistence.h"
#include "Misc/FileTime.h"
#include "Misc/MountPaths.h"
#include "Tasks/Task.h"
#include "DObject/PackageSaveOperation.h"

namespace Durin
{
	using AssetPrivate::LoadPackageBulkBytes;
	using AssetPrivate::BuildSavedAssetMetadata;

	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }
		auto WriteFailure(UnifiedError::FErrorId Code, std::string Message) -> FSavePackageResult { return {.Error = UnifiedError::FError{Code, std::move(Message)}}; }

		auto GetPhysicalPath(const FPackagePath& Path) -> std::string
		{
			const FAssetRuntimeConfiguration& Context =
				FAssetRuntimeState::Get().GetRuntimeConfiguration();
			if (Context.IsCooked())
			{
				std::filesystem::path CookedPath;
				if (!ResolveCookedPackagePath(
					Context.GetCookRoot(), Path.GetView(), CookedPath)) return {};
				return CookedPath.generic_string();
			}
			const auto Resolved =
				FMountPaths::ResolveAssetPath(Path.GetView(), EMountPathExistence::AllowMissing);
			if (!Resolved)
				DURIN_WARN_CATEGORY(
					"AssetSystem", "Failed to resolve asset path {}: {}", Path.ToString(), (Resolved ? std::string{} : Durin::ToString(Resolved.error())));
			return Resolved ? Resolved->PhysicalPath.generic_string() + ".dasset" : std::string{};
		}

	}

	auto AssetPrivate::EncodeAssetPackageClosure(DPackage* Package,
		FAssetPackageEncodedClosure& OutClosure,
		const FAssetPackageCaptureOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		const auto* Codec = FindAssetPackageWriter(OrdinaryAssetPackageWriterVersion);
		if (!Codec)
			return {.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
				.Reason = ObjectPackage::EPackageWriterReason::UnsupportedVersion,
				.Message = "The ordinary asset package writer is unavailable."};
		ObjectPackage::FLinkerTables Linker;
		if (auto Capture = CaptureLivePackageLinker(Package, Options, Linker, Codec->FormatVersion); !Capture)
		{
			const auto& Error = Capture.error();
			return {.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
				.Reason = Error.ArchiveCode == EArchiveFailureCode::UnsupportedVersion
					? ObjectPackage::EPackageWriterReason::UnsupportedVersion : ObjectPackage::EPackageWriterReason::None,
				.Cause = ToError(Error)};
		}
		return Codec->Write(Linker, OutClosure);
	}

	auto SerializeAssetPackageBytes(
		DPackage* Package,
		FByteBuffer& OutBytes,
		const FAssetPackageSerializationOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		AssetPrivate::FAssetPackageEncodedClosure Closure;
		auto Result = AssetPrivate::EncodeAssetPackageClosure(Package, Closure, {Options});
		if (Result) OutBytes = std::move(Closure.PackageBytes);
		return Result;
	}

	auto SerializeAssetPackageClosure(
		DPackage* Package,
		FByteBuffer& OutBytes,
		FByteBuffer& OutBulkBytes,
		const FAssetPackageSerializationOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		AssetPrivate::FAssetPackageEncodedClosure Closure;
		auto Result = AssetPrivate::EncodeAssetPackageClosure(Package, Closure, {Options});
		if (!Result) return Result;
		OutBytes = std::move(Closure.PackageBytes);
		OutBulkBytes = std::move(Closure.BulkBytes);
		return {};
	}

	namespace
	{
		struct FAssetSave final : FPackageSaveOperation
		{
			ObjectPackage::FPackageRegistryData Registry;

			auto Begin(DPackage* InPackage, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
			{
				const auto& Path = InPackage->GetPackagePathIdentity();
				if (auto Ready = AssetPrivate::ValidatePackageSaveAdmission(Path); !Ready) return Ready;
				if (!InPackage->IsFullyLoaded())
					return WriteFailure(AssetLoadErrors::InUse, "Load the complete package before saving its exports.");
				FSavePackageContext SaveContext;
				SaveContext.Options.Destination = GetPhysicalPath(Path);
				if (SaveContext.Options.Destination.empty())
					return WriteFailure(AssetLoadErrors::InvalidPath, "Cannot resolve package destination.");
				SaveContext.Options.Mode = Args.Mode;
				SaveContext.Options.bKeepDirty = Args.bKeepDirty;
				if (auto Result = AssetPrivate::CaptureRedirectDestinations(InPackage, SaveContext.Options.Capture); !Result)
					return {.Error = ToError(Result.error())};
				if (auto Result = Prepare(InPackage, std::move(SaveContext), &Registry); !Result) return Result;
				if (!ArePackageAssetsValid(Registry.TopLevelAssets, Registry.PackagePath, Registry.ExportCount, Registry.HardPackageReferences))
					return WriteFailure(AssetWriteErrors::InvalidData, "Invalid saved package asset metadata.");
				return {};
			}

			auto Complete() -> FSavePackageResult
			{
				const auto& Destination = Context.Options.Destination;
				// Resolve again to check filesystem containment after staging.
				if (StageResult)
				{
					auto Resolved = FMountPaths::ResolveAssetPath(Registry.PackagePath.GetView());
					if (!Resolved || !Resolved->Mount->bContentWritable
						|| Resolved->PhysicalPath.generic_string() + ".dasset" != Destination.generic_string())
						StageResult = WriteFailure(AssetWriteErrors::StaleData, "Package destination changed while saving.");
				}
				FFilePublicationStamp Stamp;
				auto Result = FPackageSaveOperation::Complete(&Stamp);
				if (Stamp.Exists)
				{
					auto Header = FAssetPackageHeader::FromRegistry(std::move(Registry), OrdinaryAssetPackageWriterVersion);
					AssetPrivate::PublishSavedPackage(Package.Get(), Header, Destination, Stamp);
				}
				return Result;
			}
		};

		auto SaveAsset(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
		{
			FAssetSave Save;
			if (auto Ready = Save.Begin(Package, Args); !Ready) return Ready;
			Save.Stage();
			return Save.Complete();
		}
	}

	auto SavePackageAsync(DPackage* Package, const FAssetPackageSaveArgs& Args) -> Tasks::TTask<FSavePackageResult>
	{
		auto Reject = [](UnifiedError::FError Error) {
			return Tasks::MakeCompletedTask(FSavePackageResult{.Error = std::move(Error)});
		};
		if (auto Ready = PackageSavePrivate::CheckAsyncAdmission(); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		if (!FAssetRuntimeState::Get().IsAcceptingRequests())
			return Reject(UnifiedError::FError{AssetWriteErrors::StaleData, "Asset saves are not accepting asynchronous work."});
		if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
			return Reject(UnifiedError::FError{AssetWriteErrors::InvalidData, "Async save requires a loaded asset package."});
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("save", ""); !Guard) return Reject(std::move(Guard.error()));
		if (FAssetRuntimeState::Get().GetRuntimeConfiguration().IsCooked())
			return Reject(UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved."});
		const auto Path = Package->GetPackagePathIdentity();
		if (FindResidentPackage(Path) != Package)
			return Reject(UnifiedError::FError{AssetWriteErrors::StaleData, "Package destination is unavailable."});
		auto Save = std::make_shared<FAssetSave>();
		if (auto Ready = Save->Begin(Package, Args); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		return FPackageSaveOperation::Launch(std::move(Save));
	}

	auto SavePackages(
		std::span<DPackage* const> Packages,
		const FAssetPackageSaveArgs& Args) -> FAssetBatchSaveResult
	{
		return FAssetRuntimeState::Get().GetMutationCoordinator().SavePackages(Packages, Args);
	}

	auto FAssetMutationCoordinator::SavePackages(
		std::span<DPackage* const> Packages, const FAssetPackageSaveArgs& Args) -> FAssetBatchSaveResult
	{
		FAssetBatchSaveResult Batch;
		auto Fail = [&](FSavePackageResult Result, const FPackagePath& Path = {}) {
			Batch.FailedPackage = Path;
			Batch.Result = std::move(Result);
			return std::move(Batch);
		};
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("save", ""); !Guard) return Fail(FSavePackageResult{.Error = Guard.error()});
		if (Packages.empty()) return Fail(WriteFailure(AssetWriteErrors::InvalidData, "A save batch must contain at least one package."));
		if (RuntimeConfiguration.IsCooked()) return Fail(WriteFailure(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved."));
		const std::vector<DPackage*> Ordered(Packages.begin(), Packages.end());
		std::unordered_set<FPackagePath> Paths;
		for (DPackage* Package : Ordered)
		{
			FPackagePath Path;
			if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate()
				|| !FPackagePath::TryCreate(Package->GetPackagePath(), Path))
				return Fail(WriteFailure(AssetWriteErrors::InvalidData, "The save batch contains an invalid package."));
			if (!Paths.insert(Path).second) return Fail(WriteFailure(AssetWriteErrors::AlreadyExists, "The save batch contains a duplicate package."), Path);
			Batch.Result = SaveAsset(Package, Args);
			if (!Batch.Result)
			{
				Batch.FailedPackage = Path;
				return Batch;
			}
			Batch.SavedPackages.push_back(Path);
		}
		return Batch;
	}

	auto AdmitAssetPackageToCatalog(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
	{
		return FAssetRuntimeState::Get().GetMutationCoordinator().AdmitAssetPackageToCatalog(Path);
	}

	auto FAssetMutationCoordinator::AdmitAssetPackageToCatalog(
		const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
	{
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("mutation", ""); !Guard) return std::unexpected(Guard.error());
		if (!Path.IsValid())
			return Error(AssetWriteErrors::InvalidPath, "The asset admission path is invalid.");
		if (Durin::FindPackageExact(Path) || FindResidentPackage(Path))
			return Error(AssetWriteErrors::AlreadyExists,
				"The asset admission path is already occupied.");
		const std::string PhysicalPath = GetPhysicalPath(Path);
		if (PhysicalPath.empty())
			return Error(AssetWriteErrors::InvalidPath,
				"The asset admission path is outside mounted package content.");
		FAssetPackageHeader Header;
		if (FAssetRegistryResult Result = ReadAssetPackageHeader(
			PhysicalPath, Path, Header); !Result)
			return std::unexpected(Durin::ToError(Result));
		auto ReadAccess = FPackageFileAccess::TryReadPackage(std::filesystem::path(PhysicalPath));
		if (!ReadAccess) return Error(AssetWriteErrors::InUse, "Package output is being written.");
		auto Loaded = FFileHelper::LoadFileToArray(PhysicalPath);
		if (!Loaded) return std::unexpected(ToError(Loaded.error()));
		FByteBuffer Bytes = std::move(*Loaded);
		FByteBuffer BulkBytes;
		if (auto Result = LoadPackageBulkBytes(PhysicalPath, BulkBytes); !Result)
			return std::unexpected(Result.error());
		if (auto Result = ValidateAssetPackageBytes(Bytes, Path, BulkBytes); !Result)
			return std::unexpected(Result.error());
		std::error_code ErrorCode;
		const auto LastWriteTime = std::filesystem::last_write_time(
			PhysicalPath, ErrorCode);
		if (ErrorCode)
			return Error(AssetWriteErrors::IoError,
				"The asset package timestamp could not be read for admission.");
		const uintmax_t FileSize = std::filesystem::file_size(
			PhysicalPath, ErrorCode);
		if (ErrorCode)
			return Error(AssetWriteErrors::IoError,
				"The asset package size could not be read for admission.");
		const auto Expected = CaptureAssetRegistryPublication();
		if (!Expected.bReferenceIndexComplete || !Expected.ReferenceErrors.empty())
			return Error(AssetWriteErrors::StaleData, "Asset metadata cannot publish while the reference index is incomplete.");
		if (auto Published = PublishAssetRegistryDelta({.ExpectedRevision = Expected.ExpectedRevision,
			.Adds = {BuildSavedAssetMetadata(Header, PhysicalPath, FileSize, LastWriteTime)}}); !Published)
			return std::unexpected(Durin::ToError(Published));
		return {};
	}


	auto FAssetMutationCoordinator::SavePackage(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
	{
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("mutation", ""); !Guard) return {.Error = Guard.error()};
		if (auto Admission = FAssetRuntimeState::Get().CheckRequestAdmission(); !Admission)
			return {.Error = Admission.error()};
		if (RuntimeConfiguration.IsCooked()) return WriteFailure(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved.");
		if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
			return WriteFailure(AssetWriteErrors::InvalidData, "A live persistent package is required.");
		return SaveAsset(Package, Args);
	}

}
