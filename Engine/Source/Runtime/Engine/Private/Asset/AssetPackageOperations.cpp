#include "AssetLiveLoadGuard.h"
#include "Misc/PackageFilePath.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "Asset/RegistryOperations.h"
#include "AssetRuntimeStateInternal.h"
#include "Hash/XxHash.h"
#include "AssetPackageInspectionInternal.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/RegistryResult.h"
#include "AssetRegistry/Publication.h"
#include "Asset/PackageSaveBatch.h"
#include "Threading/RunnableThread.h"
#include "AssetPackageLinker.h"
#include "AssetPackageCaptureOptions.h"
#include "AssetPackageSaveInternal.h"
#include "Asset/PackageResource.h"

#include "DObject/Package.h"
#include "Misc/FileHelper.h"
#include "DObject/PackagePersistence.h"
#include "Misc/FileTime.h"
#include "Misc/MountPaths.h"
#include "Tasks/Task.h"
#include "DObject/PackageSavePolicy.h"
#include "DObject/PackageSaveQueue.h"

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

	auto SerializeAssetPackageBytes(DPackage* Package, FByteBuffer& OutBytes,
		const FAssetPackageSerializationOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		FByteBuffer Bulk;
		return SerializeAssetPackageClosure(Package, OutBytes, Bulk, Options);
	}

	auto SerializeAssetPackageClosure(DPackage* Package, FByteBuffer& OutBytes, FByteBuffer& OutBulkBytes,
		const FAssetPackageSerializationOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		ObjectPackage::FLinkerTables Linker;
		if (auto Capture = CapturePackage(Package, Linker, Options.Mode, AssetPrivate::MakeAssetCaptureOptions(Options)); !Capture)
		{
			const auto& Error = Capture.error();
			return {.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
				.Reason = Error.ArchiveCode == EArchiveFailureCode::UnsupportedVersion
					? ObjectPackage::EPackageWriterReason::UnsupportedVersion : ObjectPackage::EPackageWriterReason::None,
				.Cause = ToError(Error)};
		}
		return ObjectPackage::WritePackage(Linker, OutBytes, OutBulkBytes);
	}

	namespace
	{
		class FAssetSavePolicy final : public IPackageSavePolicy
		{
			auto ValidateMetadata(const ObjectPackage::FPackageMetadata& Registry) -> FSavePackageResult override
			{
				if (!ArePackageAssetsValid(Registry.TopLevelAssets, Registry.PackagePath, Registry.Summary.ExportCount, Registry.HardPackageDependencies))
					return WriteFailure(AssetWriteErrors::InvalidData, "Invalid saved package asset metadata.");
				return {};
			}

			auto ValidateDestination(const ObjectPackage::FPackageMetadata& Registry,
				const std::filesystem::path& Destination) -> FSavePackageResult override
			{
				auto Resolved = FMountPaths::ResolveAssetPath(Registry.PackagePath.GetView());
				if (!Resolved || !Resolved->Mount->bContentWritable
					|| PackageFiles::Destination(Resolved->PhysicalPath, PackageExtension(Registry.Summary.PackageFlags)) != Destination)
					return WriteFailure(AssetWriteErrors::StaleData, "Package destination changed while saving.");
				// Saving can replace or remove the sidecar. The writer holds the
				// destination files, so do not try to reopen their headers here.
				const auto Bulk = PackageFiles::Bulk(Destination);
				std::error_code Error;
				const bool WritesBulk = Registry.Summary.BulkDataSize != 0 || std::filesystem::exists(Bulk, Error);
				if (Error) return WriteFailure(AssetWriteErrors::IoError, Error.message());
				if (WritesBulk)
				{
					const auto Candidates = CaptureCompanionCandidates(std::span{&Bulk, 1}, {Registry.PackagePath});
					for (const auto& [Path, Data] : Candidates.Assets)
					{
						const auto Status = std::filesystem::symlink_status(Data.PhysicalPath, Error);
						if (Status.type() != std::filesystem::file_type::not_found)
							return WriteFailure(AssetWriteErrors::InUse,
								std::format("Package {} conflicts with bulk destination {}.", Path.ToString(), Bulk.generic_string()));
					}
				}
				return {};
			}

			auto Publish(DPackage* Package, const std::filesystem::path& Destination,
				ObjectPackage::FPackageMetadata&& Metadata) -> std::optional<UnifiedError::FError> override
			{
				FFilePublicationStamp Stamp;
				std::optional<FFileSystemError> Error;
				if (!FFilePublicationStamp::Inspect(Destination, Stamp, &Error) || !Stamp.Exists)
					return UnifiedError::FError{PackageSaveErrors::PublicationFailed, Error ? Error->GetMessage() : "Committed package disappeared."};
				auto Header = FAssetPackageHeader::FromMetadata(std::move(Metadata));
				AssetPrivate::PublishSavedPackage(Package, Header, Destination, Stamp);
				return {};
			}
		};

		auto PrepareAssetSave(DPackage* Package, const FAssetPackageSaveArgs& Args,
			FPackageSaveOptions& Options) -> FSavePackageResult
		{
			if (!FAssetLiveLoadGuard::Check()) return {.Error = FAssetLiveLoadGuard::RejectionError("save")};
			auto& Runtime = FAssetRuntimeState::Get();
			if (auto Ready = Runtime.CheckRequestAdmission(); !Ready) return {.Error = Ready.error()};
			if (Runtime.GetRuntimeConfiguration().IsCooked())
				return WriteFailure(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved.");
			if (Package && Package->IsGraphPrivate() && Package->OwnsPackageRegistration())
				return WriteFailure(AssetLoadErrors::InUse, "An incomplete package cannot be saved.");
			if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
				return WriteFailure(AssetWriteErrors::InvalidData, "A live persistent package is required.");

			const auto& Path = Package->GetPackagePathIdentity();
			if (auto Ready = AssetPrivate::ValidatePackageSaveAdmission(Path); !Ready) return Ready;
			if (FindResidentPackage(Path) != Package)
				return WriteFailure(AssetWriteErrors::StaleData, "Package destination is unavailable.");
			if (!Package->IsFullyLoaded())
				return WriteFailure(AssetLoadErrors::InUse, "Load the complete package before saving its exports.");
			const auto Resolved = FMountPaths::ResolveAssetPath(Path.GetView(), EMountPathExistence::AllowMissing);
			if (!Resolved) return WriteFailure(AssetLoadErrors::InvalidPath, Durin::ToString(Resolved.error()));
			Options.Destination = PackageFiles::Destination(Resolved->PhysicalPath, Package->GetPreferredExtension());
			Options.Mode = Args.Mode;
			Options.bKeepDirty = Args.bKeepDirty;
			Options.Capture = AssetPrivate::MakeAssetCaptureOptions({.ExternalPackageRoots = Args.ExternalPackageRoots});
			Options.Policy = std::make_shared<FAssetSavePolicy>();
			return {};
		}
	}

	auto SavePackageDetailed(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
	{
		FPackageSaveOptions Options;
		if (auto Ready = PrepareAssetSave(Package, Args, Options); !Ready) return Ready;
		return Package->Save(Options);
	}

	auto SavePackageAsync(DPackage* Package, const FAssetPackageSaveArgs& Args) -> Tasks::TTask<FSavePackageResult>
	{
		FPackageSaveOptions Options;
		if (auto Ready = PrepareAssetSave(Package, Args, Options); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		return Package->SaveAsync(Options);
	}

	struct FAssetSaveBatch::FImpl
	{
		FAssetPackageSaveArgs Args;
		FPackageSaveQueue Queue;
		const size_t Count;
		FAssetBatchSaveResult Report;
		bool bCanceled = false;

		FImpl(std::span<DPackage* const> Input, FAssetPackageSaveArgs InArgs)
			: Args(std::move(InArgs)), Count(Input.size())
		{
			check(IsInGameThread());
			Report.Outcomes.resize(Input.size());
			std::unordered_set<FPackagePath> Seen;
			for (size_t I = 0; I < Input.size(); ++I)
			{
				auto* Package = Input[I];
				auto& Row = Report.Outcomes[I];
				if (!Package || Package->IsPendingKill() || !Package->IsAssetPackage() || Package->IsGraphPrivate())
					Row.Result = WriteFailure(AssetWriteErrors::InvalidData, "The save batch contains an invalid package.");
				else
				{
					Row.Path = Package->GetPackagePathIdentity();
					if (!Seen.insert(Row.Path).second)
						Row.Result = WriteFailure(AssetWriteErrors::AlreadyExists, "The save batch contains a duplicate package.");
					else Queue.Enqueue(I, *Package);
				}
			}
		}

		auto Prepare(FAssetSaveBatch& Batch, size_t I, DPackage* Package, FPackageSaveOptions& Options) -> FSavePackageResult
		{
			const auto& Path = Report.Outcomes[I].Path;
			if (Package->IsPendingKill() || FindResidentPackage(Path) != Package)
				return WriteFailure(AssetWriteErrors::StaleData, "The selected package is no longer available.");
			if (Batch.Prepare)
				if (auto Ready = Batch.Prepare(Package); !Ready) return Ready;
			if (Package->GetPackagePathIdentity() != Path)
				return WriteFailure(AssetWriteErrors::StaleData, "The selected package changed during preparation.");
			return PrepareAssetSave(Package, Args, Options);
		}

		auto Advance(FAssetSaveBatch& Batch, bool bWait) -> bool
		{
			check(IsInGameThread());
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
			auto Continue = [&] {
				if (!bCanceled && Batch.CanContinue && !Batch.CanContinue()) bCanceled = true;
				return !bCanceled;
			};
			const FPackageSaveQueue::FCallbacks Callbacks{
				.Prepare = [&](size_t I, DPackage* Package, FPackageSaveOptions& Options) {
					return Prepare(Batch, I, Package, Options);
				},
				.CanContinue = Continue,
				.Complete = [&](size_t I, FSavePackageResult Result) {
					auto& Row = Report.Outcomes[I];
					Row.Result = std::move(Result);
					return !Row.Result && !bCanceled && Row.Result.State == EPackageWriteState::NotCommitted
						&& Batch.ShouldRetry && Batch.ShouldRetry(Row);
				}};
			while (Queue.NumOutstanding())
			{
				if (!Continue())
					for (size_t I : Queue.CancelPending())
						Report.Outcomes[I].Result = WriteFailure(AssetWriteErrors::Cancelled, "Save cancelled before submission.");
				if (!Queue.Advance(Callbacks, bWait) && !bCanceled) break;
				if (!bWait && (bCanceled || std::chrono::steady_clock::now() >= Deadline)) break;
			}
			return Queue.NumOutstanding() == 0;
		}
	};

	FAssetSaveBatch::FAssetSaveBatch(std::span<DPackage* const> Input, FAssetPackageSaveArgs Args)
		: Impl(std::make_unique<FImpl>(Input, std::move(Args))) {}
	FAssetSaveBatch::~FAssetSaveBatch() = default;
	auto FAssetSaveBatch::Tick() -> bool { return Impl->Advance(*this, false); }
	auto FAssetSaveBatch::Cancel() -> void { Impl->bCanceled = true; }
	auto FAssetSaveBatch::IsCanceled() const -> bool { return Impl->bCanceled; }
	auto FAssetSaveBatch::NumPackages() const -> size_t { return Impl->Count; }
	auto FAssetSaveBatch::NumCompleted() const -> size_t { return NumPackages() - Impl->Queue.NumOutstanding(); }
	auto FAssetSaveBatch::Finish() -> FAssetBatchSaveResult
	{
		Impl->Advance(*this, true);
		return std::move(Impl->Report);
	}

	auto SavePackages(std::span<DPackage* const> Packages, const FAssetPackageSaveArgs& Args) -> FAssetBatchSaveResult
	{
		return FAssetSaveBatch(Packages, Args).Finish();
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
		if (auto Published = PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(),
			.Adds = {BuildSavedAssetMetadata(Header, PhysicalPath, FileSize, LastWriteTime)}}); !Published)
			return std::unexpected(Durin::ToError(Published));
		return {};
	}
}
