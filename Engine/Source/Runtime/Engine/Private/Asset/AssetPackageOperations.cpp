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
#include "Asset/PackageSaveBatch.h"
#include "Threading/RunnableThread.h"
#include "DObject/StrongObjectPtr.h"
#include "AssetPackageLinker.h"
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
		if (auto Capture = AssetPrivate::CaptureLivePackageLinker(Package, {Options}, Linker); !Capture)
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
				return {};
			}

			auto Publish(DPackage* Package, const std::filesystem::path& Destination, FCommittedPackage&& Revision) -> void override
			{
				auto Header = FAssetPackageHeader::FromMetadata(std::move(Revision.Metadata));
				AssetPrivate::PublishSavedPackage(Package, Header, Destination, Revision.Stamp);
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
			Options.Capture.ExternalPackageRoots = Args.ExternalPackageRoots;
			if (auto Result = AssetPrivate::CaptureRedirectDestinations(Package, Options.Capture); !Result)
				return {.Error = ToError(Result.error())};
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
		FAssetBatchSaveResult Report;
		std::vector<DPackage*> Packages;
		std::vector<TStrongObjectPtr<DObject>> Owners;
		std::deque<size_t> Pending;
		bool bCanceled = false;

		FImpl(std::span<DPackage* const> Input, FAssetPackageSaveArgs InArgs)
			: Args(std::move(InArgs)), Packages(Input.begin(), Input.end())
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
					else
					{
						Owners.emplace_back(Package);
						for (auto* Asset : Package->GetTopLevelAssets()) Owners.emplace_back(Asset);
						Pending.push_back(I);
					}
				}
			}
		}

		auto Record(FAssetSaveBatch& Batch, size_t I, FSavePackageResult Result) -> void
		{
			auto& Row = Report.Outcomes[I];
			Row.Result = std::move(Result);
			if (!Row.Result && !bCanceled && Row.Result.State == EPackageWriteState::NotCommitted
				&& Batch.ShouldRetry && Batch.ShouldRetry(Row))
			{
				// Honor retries before the next selection, preserving any captured revision at the front.
				Pending.insert(Pending.begin() + (Queue.HasDeferred() ? 1 : 0), I);
			}
		}

		auto Prepare(FAssetSaveBatch& Batch, size_t I, FPackageSaveOptions& Options) -> FSavePackageResult
		{
			auto* Package = Packages[I];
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
			auto Continue = [&] { return !bCanceled && (!Batch.CanContinue || Batch.CanContinue()); };
			while (!Pending.empty() || Queue.NumRunning())
			{
				if (!Continue()) bCanceled = true;
				if (bCanceled && !Pending.empty())
				{
					Queue.DiscardDeferred();
					for (size_t I : Pending)
						Report.Outcomes[I].Result = WriteFailure(AssetWriteErrors::Cancelled, "Save cancelled before submission.");
					Pending.clear();
				}
				const bool CanSubmit = !Pending.empty() && Queue.CanSubmit();
				if (auto Done = Queue.TakeCompleted(bWait && !CanSubmit))
					Record(Batch, Done->Index, std::move(Done->Result));
				else if (CanSubmit)
				{
					const size_t I = Pending.front();
					auto Submission = Queue.Submit(I, Packages[I],
						[&](FPackageSaveOptions& Options) { return Prepare(Batch, I, Options); }, Continue, bWait);
					if (auto* Reported = std::get_if<FSavePackageResult>(&Submission))
					{
						Pending.pop_front();
						Record(Batch, I, std::move(*Reported));
					}
					else
					{
						using ESubmission = FPackageSaveQueue::ESubmission;
						const auto Status = std::get<ESubmission>(Submission);
						if (Status == ESubmission::Accepted) Pending.pop_front();
						else if (Status == ESubmission::Cancelled) bCanceled = true;
						else if (!bWait) break;
					}
				}
				else break;
				if (!bWait && std::chrono::steady_clock::now() >= Deadline) break;
			}
			return Pending.empty() && !Queue.NumRunning();
		}
	};

	FAssetSaveBatch::FAssetSaveBatch(std::span<DPackage* const> Input, FAssetPackageSaveArgs Args)
		: Impl(std::make_unique<FImpl>(Input, std::move(Args))) {}
	FAssetSaveBatch::~FAssetSaveBatch() = default;
	auto FAssetSaveBatch::Tick() -> bool { return Impl->Advance(*this, false); }
	auto FAssetSaveBatch::Cancel() -> void { Impl->bCanceled = true; }
	auto FAssetSaveBatch::IsCanceled() const -> bool { return Impl->bCanceled; }
	auto FAssetSaveBatch::NumPackages() const -> size_t { return Impl->Packages.size(); }
	auto FAssetSaveBatch::NumCompleted() const -> size_t { return NumPackages() - Impl->Pending.size() - Impl->Queue.NumRunning(); }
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
		const auto Expected = CaptureAssetRegistryPublication();
		if (!Expected.bReferenceIndexComplete || !Expected.ReferenceErrors.empty())
			return Error(AssetWriteErrors::StaleData, "Asset metadata cannot publish while the reference index is incomplete.");
		if (auto Published = PublishAssetRegistryDelta({.ExpectedRevision = Expected.ExpectedRevision,
			.Adds = {BuildSavedAssetMetadata(Header, PhysicalPath, FileSize, LastWriteTime)}}); !Published)
			return std::unexpected(Durin::ToError(Published));
		return {};
	}
}
