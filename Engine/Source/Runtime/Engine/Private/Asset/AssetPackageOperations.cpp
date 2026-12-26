#include "AssetLiveLoadGuard.h"
#include "Misc/PackageFilePath.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "Asset/RegistryOperations.h"
#include "AssetRuntimeStateInternal.h"
#include "Hash/XxHash.h"
#include "AssetPackageInspectionInternal.h"
#include "AssetRegistry/RegistryResult.h"
#include "AssetRegistry/Publication.h"
#include "Asset/PackageSerialization.h"
#include "AssetPackageTaggedCodec.h"
#include "AssetPackageLinker.h"
#include "AssetPackageSaveInternal.h"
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
	using AssetPrivate::FAssetLiveLoadGuard;
	using AssetPrivate::BuildSavedAssetMetadata;

	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }
		auto WriteFailure(UnifiedError::FErrorId Code, std::string Message) -> FSavePackageResult { return {.Error = UnifiedError::FError{Code, std::move(Message)}}; }

		auto GetPhysicalPath(const FPackagePath& Path) -> std::expected<std::string, std::string>
		{
			const FAssetRuntimeConfiguration& Context =
				FAssetRuntimeState::Get().GetRuntimeConfiguration();
			if (Context.IsCooked())
			{
				const auto Identity = FAssetRuntimeState::Get().FindCookedPackage(Path);
				std::filesystem::path CookedPath;
				if (!Identity || !ResolveCookedPackagePath(
					Context.GetCookContentRoot(), Path.GetView(), Identity->Extension, CookedPath)) return std::unexpected("Cannot resolve cooked package " + Path.ToString());
				return CookedPath.generic_string();
			}
			const auto Resolved =
				FMountPaths::ResolveAssetPath(Path.GetView(), EMountPathExistence::AllowMissing);
			if (!Resolved) return std::unexpected(Durin::ToString(Resolved.error()));
			auto File = PackageFiles::FindExisting(Resolved->PhysicalPath);
			if (!File) return std::unexpected(Path.ToString() + ": " + (File.error() == std::errc::file_exists
				? "both .dasset and .dmap exist" : File.error().message()));
			return File->generic_string();
		}

	}

	auto AssetPrivate::EncodeAssetPackageClosure(DPackage* Package,
		FAssetPackageEncodedClosure& OutClosure,
		const FAssetPackageCaptureOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		ObjectPackage::FLinkerTables Linker;
		if (auto Capture = CaptureLivePackageLinker(Package, Options, Linker); !Capture)
		{
			const auto& Error = Capture.error();
			return {.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
				.Reason = Error.ArchiveCode == EArchiveFailureCode::UnsupportedVersion
					? ObjectPackage::EPackageWriterReason::UnsupportedVersion : ObjectPackage::EPackageWriterReason::None,
				.Cause = ToError(Error)};
		}
		return TaggedPackage::EncodeLinker(Linker, OutClosure);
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
			ObjectPackage::FPackageMetadata Registry;

			auto Begin(DPackage* InPackage, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
			{
				const auto& Path = InPackage->GetPackagePathIdentity();
				if (auto Ready = AssetPrivate::ValidatePackageSaveAdmission(Path); !Ready) return Ready;
				if (!InPackage->IsFullyLoaded())
					return WriteFailure(AssetLoadErrors::InUse, "Load the complete package before saving its exports.");
				FSavePackageContext SaveContext;
				const auto Resolved = FMountPaths::ResolveAssetPath(Path.GetView(), EMountPathExistence::AllowMissing);
				if (!Resolved) return WriteFailure(AssetLoadErrors::InvalidPath, Durin::ToString(Resolved.error()));
				SaveContext.Options.Destination = PackageFiles::Destination(Resolved->PhysicalPath, InPackage->GetPreferredExtension());
				SaveContext.Options.Mode = Args.Mode;
				SaveContext.Options.bKeepDirty = Args.bKeepDirty;
				SaveContext.Options.Capture.ExternalPackageRoots = Args.ExternalPackageRoots;
				if (auto Result = AssetPrivate::CaptureRedirectDestinations(InPackage, SaveContext.Options.Capture); !Result)
					return {.Error = ToError(Result.error())};
				if (auto Result = Prepare(InPackage, std::move(SaveContext), &Registry); !Result) return Result;
				if (!ArePackageAssetsValid(Registry.TopLevelAssets, Registry.PackagePath, Registry.Summary.ExportCount, Registry.HardPackageDependencies))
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
						|| PackageFiles::Destination(Resolved->PhysicalPath, PackageExtension(Registry.Summary.PackageFlags)) != Destination)
						StageResult = WriteFailure(AssetWriteErrors::StaleData, "Package destination changed while saving.");
				}
				FFilePublicationStamp Stamp;
				auto Result = FPackageSaveOperation::Complete(&Stamp);
				if (Stamp.Exists)
				{
					auto Header = FAssetPackageHeader::FromMetadata(std::move(Registry));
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
		if (!FAssetLiveLoadGuard::Check())
			return Reject(FAssetLiveLoadGuard::RejectionError("save"));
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
		if (!FAssetLiveLoadGuard::Check())
			return Fail(FSavePackageResult{.Error = FAssetLiveLoadGuard::RejectionError("save")});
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
		if (!FAssetLiveLoadGuard::Check())
			return std::unexpected(FAssetLiveLoadGuard::RejectionError("mutation"));
		if (!Path.IsValid())
			return Error(AssetWriteErrors::InvalidPath, "The asset admission path is invalid.");
		if (Durin::FindPackageExact(Path) || FindResidentPackage(Path))
			return Error(AssetWriteErrors::AlreadyExists,
				"The asset admission path is already occupied.");
		const auto File = GetPhysicalPath(Path);
		if (!File) return Error(AssetWriteErrors::InvalidPath, File.error());
		const auto& PhysicalPath = *File;
		auto ReadAccess = FPackageFileAccess::TryReadPackage(std::filesystem::path(PhysicalPath));
		if (!ReadAccess) return Error(AssetWriteErrors::InUse, "Package output is being written.");
		auto Loaded = FFileHelper::LoadFileToArray(PhysicalPath, {.MaximumBytes = ObjectPackage::DastMaximumPackageBytes});
		if (!Loaded) return std::unexpected(ToError(Loaded.error()));
		if (FAssetRuntimeState::Get().GetRuntimeConfiguration().IsCooked())
			if (auto Valid = FAssetRuntimeState::Get().ValidateCookedPackage(Path, FXxHash128::HashBuffer(*Loaded)); !Valid)
				return Valid;
		ObjectPackage::FLinkerTables Linker;
		if (auto Read = AssetPrivate::ReadPackageWithCompanion(PhysicalPath, Path, *Loaded, Linker); !Read)
			return Read;
		auto Header = FAssetPackageHeader::FromMetadata(std::move(Linker.Metadata));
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
		if (!FAssetLiveLoadGuard::Check())
			return {.Error = FAssetLiveLoadGuard::RejectionError("mutation")};
		if (auto Admission = FAssetRuntimeState::Get().CheckRequestAdmission(); !Admission)
			return {.Error = Admission.error()};
		if (RuntimeConfiguration.IsCooked()) return WriteFailure(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved.");
		if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
			return WriteFailure(AssetWriteErrors::InvalidData, "A live persistent package is required.");
		return SaveAsset(Package, Args);
	}

}
