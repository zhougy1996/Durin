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
#include "Tasks/TaskScheduler.h"
#include "Threading/RunnableThread.h"
#include "AssetPackageTaggedCodec.h"
#include "AssetPackageLinker.h"
#include "AssetPackageSaveInternal.h"
#include "Asset/PackageResource.h"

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
				if (FindResidentPackage(Path) != InPackage)
					return WriteFailure(AssetWriteErrors::StaleData, "Package destination is unavailable.");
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

			auto SaveNow() -> FSavePackageResult
			{
				Stage();
				return Complete();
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

		auto ValidateAssetSave(DPackage* Package) -> FSavePackageResult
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
			return {};
		}
	}

	auto SavePackageAsync(DPackage* Package, const FAssetPackageSaveArgs& Args) -> Tasks::TTask<FSavePackageResult>
	{
		if (auto Ready = PackageSavePrivate::CheckAsyncAdmission(0, nullptr, Package); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		if (auto Ready = ValidateAssetSave(Package); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		auto Save = std::make_shared<FAssetSave>();
		if (auto Ready = Save->Begin(Package, Args); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		return FPackageSaveOperation::Launch(Save);
	}

	struct FAssetSaveBatch::FImpl
	{
		using FTask = Tasks::TTask<FSavePackageResult>;
		// Keep file workers fed without queuing a frame's worth of commit callbacks.
		static constexpr size_t Window = 8;
		FAssetPackageSaveArgs Args;
		struct FPendingWrite
		{
			size_t Index;
			FTask Completion;
			Tasks::FTask Disk;
		};
		FAssetBatchSaveResult Report;
		std::vector<DPackage*> Packages;
		std::vector<TStrongObjectPtr<DObject>> Owners;
		std::deque<size_t> Pending;
		std::vector<FPendingWrite> Running;
		std::shared_ptr<FAssetSave> Captured;
		bool bCanceled = false;

		FImpl(std::span<DPackage* const> Input, FAssetPackageSaveArgs InArgs)
			: Args(std::move(InArgs)), Packages(Input.begin(), Input.end())
		{
			check(IsInGameThread());
			Report.Outcomes.resize(Input.size());
			Running.reserve(Window);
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
				// A capacity-delayed snapshot still belongs to the front member.
				if (Captured) Pending.push_back(I);
				else Pending.push_front(I);
			}
		}

		auto Capture(FAssetSaveBatch& Batch, size_t I) -> FSavePackageResult
		{
			auto* Package = Packages[I];
			const auto& Path = Report.Outcomes[I].Path;
			if (Package->IsPendingKill() || FindResidentPackage(Path) != Package)
				return WriteFailure(AssetWriteErrors::StaleData, "The selected package is no longer available.");
			if (Batch.Prepare)
				if (auto Ready = Batch.Prepare(Package); !Ready) return Ready;
			if (auto Ready = ValidateAssetSave(Package); !Ready) return Ready;
			if (Package->GetPackagePathIdentity() != Path)
				return WriteFailure(AssetWriteErrors::StaleData, "The selected package changed during preparation.");
			Captured = std::make_shared<FAssetSave>();
			return Captured->Begin(Package, Args);
		}

		auto Admit(FAssetSaveBatch& Batch, bool Async) -> Tasks::FTask
		{
			const size_t I = Pending.front();
			Tasks::FTask Event;
			FSavePackageResult Ready;
			if (Async && !Captured) Ready = PackageSavePrivate::CheckAsyncAdmission(0, &Event, Packages[I]);
			if (Event.IsValid()) return Event;
			if (Ready && !Captured) Ready = Capture(Batch, I);
			if (Ready && Batch.CanContinue && !Batch.CanContinue()) bCanceled = true;
			if (bCanceled) return {};
			if (Ready && Async)
			{
				auto Task = FPackageSaveOperation::Launch(Captured, &Event);
				if (!Task.IsValid()) return Event;
				Running.push_back({I, std::move(Task), std::move(Event)});
			}
			else
			{
				if (Ready) Ready = Captured->SaveNow();
			}
			Pending.pop_front();
			Captured.reset();
			if (!Ready || !Async) Record(Batch, I, std::move(Ready));
			return {};
		}

		// EndSave runs on this thread. WaitAny must only see worker events,
		// then retract just the corresponding GameThread continuation.
		auto WaitForWrite() const -> void
		{
			std::array<Tasks::FTask, Window> Events;
			for (size_t I = 0; I < Running.size(); ++I) Events[I] = Running[I].Disk;
			const auto Index = Tasks::WaitAny(std::span{Events}.first(Running.size()));
			Running[Index].Completion.Wait(std::numeric_limits<double>::infinity());
		}

		auto Advance(FAssetSaveBatch& Batch, bool bWait) -> bool
		{
			check(IsInGameThread());
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
			const bool Async = !bWait || (IsTaskSchedulerRunning() && IsGameThreadAcceptingTasks());
			while (!Pending.empty() || !Running.empty())
			{
				if (!bCanceled && Batch.CanContinue && !Batch.CanContinue()) bCanceled = true;
				if (bCanceled && !Pending.empty())
				{
					Captured.reset();
					for (size_t I : Pending)
						Report.Outcomes[I].Result = WriteFailure(AssetWriteErrors::Cancelled, "Save cancelled before submission.");
					Pending.clear();
				}
				auto Done = std::ranges::find_if(Running, [](const auto& Write) { return Write.Completion.IsCompleted(); });
				if (Done != Running.end())
				{
					Record(Batch, Done->Index, Done->Completion.GetResult());
					Running.erase(Done);
				}
				else if (!Pending.empty() && Running.size() < Window)
				{
					if (auto Blocker = Admit(Batch, Async); Blocker.IsValid())
					{
						if (!bWait) break;
						Blocker.Wait(std::numeric_limits<double>::infinity());
					}
				}
				else if (bWait && !Running.empty()) WaitForWrite();
				else break;
				if (!bWait && std::chrono::steady_clock::now() >= Deadline) break;
			}
			PackageSavePrivate::PollAsyncSaves();
			return Pending.empty() && Running.empty();
		}
	};

	FAssetSaveBatch::FAssetSaveBatch(std::span<DPackage* const> Input, FAssetPackageSaveArgs Args)
		: Impl(std::make_unique<FImpl>(Input, std::move(Args))) {}
	FAssetSaveBatch::~FAssetSaveBatch() = default;
	auto FAssetSaveBatch::Tick() -> bool { return Impl->Advance(*this, false); }
	auto FAssetSaveBatch::Cancel() -> void { Impl->bCanceled = true; }
	auto FAssetSaveBatch::IsCanceled() const -> bool { return Impl->bCanceled; }
	auto FAssetSaveBatch::NumPackages() const -> size_t { return Impl->Packages.size(); }
	auto FAssetSaveBatch::NumCompleted() const -> size_t { return NumPackages() - Impl->Pending.size() - Impl->Running.size(); }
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


	auto FAssetMutationCoordinator::SavePackage(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
	{
		if (auto Ready = ValidateAssetSave(Package); !Ready) return Ready;
		FAssetSave Save;
		if (auto Ready = Save.Begin(Package, Args); !Ready) return Ready;
		return Save.SaveNow();
	}
}
