#include "DObject/PackagePersistence.h"
#include "CoreGlobals.h"
#include "Async/AsyncFileHandle.h"
#include "HAL/PlatformFile.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/ThreadEvent.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FilePublication.h"
#include "Threading/RunnableThread.h"
#include "Threading/Task.h"

namespace Durin
{
	namespace PackageSavePrivate
	{
		struct FAsyncSaveState
		{
			uint64 Bytes = 0;
			Tasks::FTaskEvent Disk{"Package.WriteComplete"};
			Tasks::FTask Publication;
			FThreadEvent Admission;
			bool bAdmitted = false;
			std::function<void()> Cleanup;
		};
	}
	namespace
	{
		FPackageDestinationResolver DestinationResolver;
		std::unordered_set<const DPackage*> PreparingPackages;
		auto Reject(std::optional<UnifiedError::FError>* OutError, UnifiedError::FError Error) -> bool
		{ if (OutError) *OutError = std::move(Error); return false; }
		auto Fail(UnifiedError::FErrorId Error, std::string Message) -> FPackageWriteResult
		{ return {.Error = UnifiedError::FError{Error, std::move(Message)}}; }
		auto WritePackageFilesDirect(const std::vector<FPackageWriteFile>& Files) -> FPackageWriteResult
		{
			FPackageWriteResult Result;
			for (const auto& File : Files)
			{
				const auto& Path = File.Replacement.Destination;
				std::error_code Ec;
				if (File.Bytes.empty())
				{
					FFilePublicationStamp Stamp;
					std::optional<FFileSystemError> Error;
					if (!FFilePublicationStamp::Inspect(Path, Stamp, &Error))
					{ Result.Error = ToError(*Error); return Result; }
					if (!Stamp.Exists) continue;
					std::filesystem::remove(Path, Ec);
				}
				else
				{
					std::filesystem::create_directories(Path.parent_path(), Ec);
					if (!Ec)
					{
						auto Handle = IPlatformFile::GetPlatformPhysical().OpenWrite(Path, IPlatformFile::EOpenWriteFlags::None);
						if (!Handle) { Result.Error = ToError(Handle.error()); return Result; }
						// OpenWrite has already truncated the destination.
						Result.AffectedFiles.push_back(Path);
						Result.State = EPackageWriteState::PartiallyWritten;
						if (!(*Handle)->Write(reinterpret_cast<const uint8*>(File.Bytes.data()), static_cast<int64>(File.Bytes.size()))
							|| !(*Handle)->Flush())
							Ec = std::make_error_code(std::errc::io_error);
					}
				}
				if (Ec)
				{
					Result.Error = ToError(FFileSystemError{std::format("Cannot write package output: {}.", Path.generic_string()), Ec});
					return Result;
				}
				if (File.Bytes.empty())
				{
					Result.AffectedFiles.push_back(Path);
					Result.State = EPackageWriteState::PartiallyWritten;
				}
			}
			Result.State = EPackageWriteState::Committed;
			return Result;
		}
		std::mutex AsyncSaveMutex;
		std::vector<std::shared_ptr<PackageSavePrivate::FAsyncSaveState>> AsyncSaves;
		bool bAcceptAsyncSaves = true;
		uint32 SavePublicationDepth = 0;
		bool bDrainingSaves = false;
		thread_local bool bExecutingSaveWrite = false;
		PackageSavePrivate::EPublicationFault PublicationFault = PackageSavePrivate::EPublicationFault::None;
		uint32 AsyncSaveMaxOperations = 64;
		uint64 AsyncSaveMaxBytes = 256ull * 1024 * 1024;
		auto SnapshotSaves() -> std::vector<std::shared_ptr<PackageSavePrivate::FAsyncSaveState>>
		{ std::lock_guard Lock(AsyncSaveMutex); return AsyncSaves; }
		auto RetireAsyncSave(const std::shared_ptr<PackageSavePrivate::FAsyncSaveState>& Save) -> void
		{
			check(IsInGameThread());
			check(Save->Disk.IsCompleted() && Save->Publication.IsCompleted());
			++SavePublicationDepth;
			auto Cleanup = std::move(Save->Cleanup);
			try { if (Cleanup) Cleanup(); }
			catch (...) { DURIN_ERROR("Async package save cleanup threw an exception."); }
			Cleanup = {};
			--SavePublicationDepth;
			std::lock_guard Lock(AsyncSaveMutex);
			std::erase(AsyncSaves, Save);
		}
	}
	namespace PackageSavePrivate
	{
		auto CheckAsyncAdmission(uint64 Bytes) -> std::expected<void, UnifiedError::FError>
		{
			check(IsInGameThread());
			if (!bAcceptAsyncSaves || !IsTaskSchedulerRunning()
				|| !IsGameThreadAcceptingTasks())
				return std::unexpected(UnifiedError::FError{PackageSaveErrors::ShuttingDown, "Async saves require an accepting GameThread executor."});
			if (SavePublicationDepth != 0 || bDrainingSaves) return std::unexpected(UnifiedError::FError{PackageSaveErrors::Busy, "Async save submission during publication or drain is unsupported."});
			uint64 Retained = 0;
			std::lock_guard Lock(AsyncSaveMutex);
			for (const auto& Save : AsyncSaves) Retained += Save->Bytes;
			if (AsyncSaves.size() >= AsyncSaveMaxOperations || Bytes > AsyncSaveMaxBytes - Retained)
				return std::unexpected(UnifiedError::FError{PackageSaveErrors::Busy, "Async save capacity is exhausted."});
			return {};
		}
		auto BeginAsyncSavePublication(const std::shared_ptr<FAsyncSaveState>& Save) -> void
		{
			check(IsInGameThread());
			check(Save->Disk.IsCompleted());
			++SavePublicationDepth;
		}
		auto EndAsyncSavePublication() -> void { check(IsInGameThread() && SavePublicationDepth != 0); --SavePublicationDepth; }

		auto SubmitAsyncSaveTask(uint64 Bytes, std::function<void()> Write,
			FAsyncSavePublicationFactory MakePublication, std::function<void()> Cleanup) -> std::expected<void, UnifiedError::FError>
		{
			if (auto Result = CheckAsyncAdmission(Bytes); !Result) return Result;
			if (PublicationFault == EPublicationFault::RejectAdmission)
				return std::unexpected(UnifiedError::FError{PackageSaveErrors::ShuttingDown, "Injected save publication admission failure."});
			// Reserve ownership before creating accepted work; registration below cannot allocate.
			{ std::lock_guard Lock(AsyncSaveMutex); AsyncSaves.reserve(AsyncSaves.size() + 1); }
			// Only submission rollback and the real I/O task share this slot. The
			// owner retains object cleanup separately, never the write closure.
			auto WriteBody = std::make_shared<std::function<void()>>(std::move(Write));
			auto Save = std::make_shared<FAsyncSaveState>();
			Save->Bytes = Bytes; Save->Cleanup = std::move(Cleanup);
			// An event with no producer must still terminate on pool rejection or allocation failure.
			struct FUnqueuedEvent
			{
				Tasks::FTaskEvent& Event;
				bool bQueued = false;
				~FUnqueuedEvent() { if (!bQueued) Event.Trigger(); }
			} Producer{Save->Disk};
			// Writer failures use domain results. An escaping exception is fatal,
			// as it was for a task body; the pool must never swallow a lost signal.
			if (!GetAsyncFileIOThreadPool().Enqueue("Package.Write", [Save, WriteBody]() noexcept {
				Save->Admission.Wait();
				if (Save->bAdmitted)
				{
					bExecutingSaveWrite = true;
					auto Invoke = std::exchange(*WriteBody, {});
					Invoke();
					Invoke = {};
					bExecutingSaveWrite = false;
				}
				Save->Disk.Trigger();
			}))
				return std::unexpected(UnifiedError::FError{PackageSaveErrors::ShuttingDown, "File I/O pool is closed."});
			Producer.bQueued = true;
			try
			{
				Save->Publication = MakePublication(Save->Disk, Save);
				{ std::lock_guard Lock(AsyncSaveMutex); AsyncSaves.push_back(Save); }
				Save->bAdmitted = true;
			}
			catch (...)
			{
				*WriteBody = {}; Save->Cleanup = {};
				Save->Admission.Trigger();
				throw;
			}
			Save->Admission.Trigger();
			return {};
		}
		auto PollAsyncSaves() -> void
		{
			check(IsInGameThread());
			if (SavePublicationDepth != 0) return;
			for (const auto& Save : SnapshotSaves())
				if (Save->Disk.IsCompleted() && Save->Publication.IsCompleted()) RetireAsyncSave(Save);
		}
		auto SetAsyncSaveAdmission(bool bAccepting) -> void
		{ if (GIsGameThreadIdInitialized) check(IsInGameThread()); bAcceptAsyncSaves = bAccepting; }
		auto SetAsyncSavePublicationFaultForTests(EPublicationFault Fault) -> void
		{ check(IsInGameThread()); PublicationFault = Fault; }
		auto SetAsyncSaveLimitsForTests(uint32 MaxOperations, uint64 MaxBytes) -> void
		{
			check(IsInGameThread());
			std::lock_guard Lock(AsyncSaveMutex);
			check(AsyncSaves.empty());
			AsyncSaveMaxOperations = MaxOperations; AsyncSaveMaxBytes = MaxBytes;
		}
	}
	auto DPackage::HasAsyncFileWrites() -> bool
	{
		for (const auto& Save : SnapshotSaves()) if (!Save->Disk.IsCompleted()) return true;
		return false;
	}
	auto DPackage::WaitForAsyncFileWrites() -> void
	{
		requiref(!bExecutingSaveWrite, "A package write cannot wait for itself.");
		for (const auto& Save : SnapshotSaves())
			Save->Disk.Wait(std::numeric_limits<double>::infinity());
	}
	auto DPackage::DrainAsyncSaves(std::optional<UnifiedError::FError>* OutError) -> bool
	{
		if (OutError) OutError->reset();
		// Configuration-only tools may shut down before creating a GameThread.
		if (!GIsGameThreadIdInitialized && SnapshotSaves().empty()) return true;
		if (!GIsGameThreadIdInitialized || !IsInGameThread() || SavePublicationDepth != 0 || bDrainingSaves)
			return Reject(OutError, UnifiedError::FError{PackageSaveErrors::Busy, "Save publication drain requires a non-reentrant GameThread caller."});
		bDrainingSaves = true;
		struct FScope { ~FScope() { bDrainingSaves = false; } } Scope;
		const auto Cutoff = SnapshotSaves();
		for (const auto& Save : Cutoff)
			Save->Disk.Wait(std::numeric_limits<double>::infinity());
		for (const auto& Save : Cutoff)
		{
			if (IsProcessingGameThreadTasks() && Save->Publication.GetTarget() == Tasks::ETaskThread::GameThread && !Save->Publication.IsCompleted())
				return Reject(OutError, UnifiedError::FError{PackageSaveErrors::Busy, "Cannot drain pending save publications from a GameThread callback."});
			// The timed overload uses targeted retraction even with an infinite deadline.
			// A save drain must keep unrelated named-thread work queued.
			Save->Publication.Wait(std::numeric_limits<double>::infinity());
		}
		PackageSavePrivate::PollAsyncSaves();
		return true;
	}
	auto SetPackageDestinationResolver(FPackageDestinationResolver Resolver) -> void
	{
		check(IsInGameThread());
		DestinationResolver = std::move(Resolver);
	}
	struct FPackageSaveOperation::FState
	{
		TStrongObjectPtr<DPackage> Package;
		std::vector<FStrongObjectPtr> Exports;
		std::vector<FObjectKey> DiskExports;
		FXxHash128 MainDigest{};
		FPackagePath Identity;
		uint64 DetachedBytes = 0;
		FSavePackageContext Context;
		std::unique_ptr<IPackageWriteOperation> Write;
		std::optional<FThreadEvent> Worker;
		std::optional<UnifiedError::FError> StagingError;
		std::optional<FPackageWriteResult> Result;
		bool bCommitted = false;
		bool bCommitting = false;
		bool bAuthoredSave = true;
		auto Stage() -> void
		{
			if (auto Staged = Write->Stage(); !Staged)
				StagingError = std::move(Staged.error());
		}
		auto NotifySaved() -> void
		{
			if (bAuthoredSave && Package->GetPackagePathIdentity() == Identity)
			{
				Package->RecordDiskExports(std::move(DiskExports), MainDigest);
				if (!Context.Options.bKeepDirty) Package->ClearDirty();
				OnPackageSaved().Broadcast(*Package);
			}
		}
		auto Cleanup() -> void { Write.reset(); }
	};
	FPackageSaveOperation::FPackageSaveOperation() : State(std::make_unique<FState>()) {}
	FPackageSaveOperation::~FPackageSaveOperation()
	{
		check(IsInGameThread());
		if (State->Worker) State->Worker->Wait();
		if (State->bCommitted) (void)RollbackCommit();
		State->Cleanup();
	}
	auto FPackageSaveOperation::Begin(DPackage* Package, const FPackageSaveOptions& Options,
		std::optional<UnifiedError::FError>* OutError, bool bAsync) -> std::unique_ptr<FPackageSaveOperation>
	{
		return Begin(Package, FSavePackageContext{Options}, OutError, bAsync);
	}
	auto FPackageSaveOperation::Begin(DPackage* Package, const FSavePackageContext& Context,
		std::optional<UnifiedError::FError>* OutError, bool bAsync, bool bDeferStaging) -> std::unique_ptr<FPackageSaveOperation>
	{
		std::vector<FPackageWriteFile> Files;
		auto Operation = Prepare(Package, Context, OutError, Files, false);
		if (!Operation) return {};
		auto& Data = *Operation->State;
		Data.Write = Data.Context.BeginWrite(std::move(Files));
		if (bAsync)
		{
			Data.Worker.emplace();
			if (!GetAsyncFileIOThreadPool().Enqueue("Package.SaveStaging", [&Data]() noexcept {
				Data.Stage();
				Data.Worker->Trigger();
			}))
			{
				Data.Worker.reset();
				if (OutError) *OutError = UnifiedError::FError{PackageSaveErrors::ShuttingDown, "File I/O pool is closed."};
				return {};
			}
		}
		else if (!bDeferStaging) Data.Stage();
		return Operation;
	}
	auto FPackageSaveOperation::Prepare(DPackage* Package, const FSavePackageContext& Context,
		std::optional<UnifiedError::FError>* OutError, std::vector<FPackageWriteFile>& Files, bool bDirect)
		-> std::unique_ptr<FPackageSaveOperation>
	{
		const auto& Options = Context.Options;
		check(IsInGameThread());
		if (OutError) OutError->reset();
		if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
		{ if (OutError) *OutError = UnifiedError::FError{PackageSaveErrors::InvalidPackageType, "A live persistent package is required."}; return {}; }
		if (!PreparingPackages.insert(Package).second)
		{ if (OutError) *OutError = UnifiedError::FError{PackageSaveErrors::Busy, "Package preparation is already running."}; return {}; }
		struct FPreparationGuard
		{
			const DPackage* Package;
			~FPreparationGuard() { PreparingPackages.erase(Package); }
		} Guard{Package};
		auto Operation = std::unique_ptr<FPackageSaveOperation>(new FPackageSaveOperation());
		auto& Data = *Operation->State;
		Data.Package = Package;
		for (DObject* Asset : Package->GetTopLevelAssets()) Data.Exports.emplace_back(Asset);
		Data.Context = Context;
		FFileReplacement MainFile, BulkFile;
		FFilePublicationStamp MainStamp, BulkStamp;
		FByteBuffer Bytes, Bulk;
		Data.Identity = Package->GetPackagePathIdentity();
		Data.bAuthoredSave = !Options.Capture.bCooking && !Options.Capture.PropertyFilter
			&& (!Options.Capture.SaveOverrides || Options.Capture.SaveOverrides->IsEmpty());
		auto Resolver = DestinationResolver;
		MainFile.Destination = Options.Destination.empty() && Resolver ? Resolver(*Package) : Options.Destination;
		if (MainFile.Destination.empty() || MainFile.Destination.extension() != ".dasset")
		{ if (OutError) *OutError = UnifiedError::FError{PackageSaveErrors::InvalidPath, "An explicit .dasset destination or configured resolver is required."}; return {}; }
		std::error_code Ec;
		MainFile.Destination = std::filesystem::absolute(MainFile.Destination, Ec).lexically_normal();
		if (Ec) { if (OutError) *OutError = UnifiedError::FError{PackageSaveErrors::InvalidPath, Ec.message()}; return {}; }
		auto ReadAccess = FPackageFileAccess::TryReadPackage(MainFile.Destination);
		if (!ReadAccess) { if (OutError) *OutError = UnifiedError::FError{PackageSaveErrors::Busy, "Package output is being written."}; return {}; }
		BulkFile.Destination = MainFile.Destination;
		BulkFile.Destination.replace_extension(".dbulk");
		std::optional<FFileSystemError> InspectionError;
		if (!bDirect && (!FFilePublicationStamp::Inspect(MainFile.Destination, MainStamp, &InspectionError)
			|| !FFilePublicationStamp::Inspect(BulkFile.Destination, BulkStamp, &InspectionError)))
		{ if (OutError) *OutError = ToError(*InspectionError); return {}; }
		ObjectPackage::FLinkerTables Linker;
		const auto CaptureResult = Data.Context.Capture(Package, Linker, ObjectPackage::DastV12FormatVersion, &Data.DiskExports);
		if (!CaptureResult)
		{
			if (OutError) *OutError = ToError(CaptureResult.error());
			return {};
		}
		ObjectPackage::FPackageWriterResult Diagnostic;
		if (!(Diagnostic = ObjectPackage::WritePackage(Linker, Bytes, Bulk)))
		{ if (OutError) *OutError = ObjectPackage::ToError(Diagnostic); return {}; }
		if (Package->GetPackagePathIdentity() != Data.Identity)
		{ if (OutError) *OutError = UnifiedError::FError{PackageSaveErrors::StaleData, "Package changed during capture."}; return {}; }
		if (!bDirect)
		{
			const std::string Suffix = ".package-save-" + FGuid::NewGuid().ToString();
			MainFile.Staged = MainFile.Destination.string() + Suffix + ".stage.tmp";
			MainFile.Backup = MainFile.Destination.string() + Suffix + ".backup.tmp";
			BulkFile.Backup = BulkFile.Destination.string() + Suffix + ".backup.tmp";
			if (!Bulk.empty()) BulkFile.Staged = BulkFile.Destination.string() + Suffix + ".stage.tmp";
		}
		Data.MainDigest = FXxHash128::HashBuffer(Bytes);
		Data.DetachedBytes = Bytes.size() + Bulk.size();
		Files.push_back({std::move(BulkFile), BulkStamp, std::move(Bulk)});
		Files.push_back({std::move(MainFile), MainStamp, std::move(Bytes)});
		return Operation;
	}
	auto FPackageSaveOperation::IsStagingReady() const -> bool
	{ return !State->Worker || State->Worker->IsTriggered(); }
	auto FPackageSaveOperation::StageDetached() -> void { State->Stage(); }
	auto FPackageSaveOperation::GetDetachedBytes() const -> uint64 { return State->DetachedBytes; }
	auto FPackageSaveOperation::IsCompleted() const -> bool { return State->Result.has_value(); }
	auto FPackageSaveOperation::CommitStaged() -> FPackageWriteResult
	{
		check(IsInGameThread());
		auto& Data = *State;
		if (Data.Result) return *Data.Result;
		if (Data.bCommitting) return Fail(PackageSaveErrors::Busy, "Commit is already running.");
		if (Data.bCommitted) return {.State = EPackageWriteState::Committed};
		if (!IsStagingReady()) return Fail(PackageSaveErrors::Busy, "Staging is still running.");
		auto FinishFailure = [&](FPackageWriteResult Result) {
			Data.Cleanup(); Data.Result = Result; return Result;
		};
		if (Data.StagingError) return FinishFailure(FPackageWriteResult{.Error = Data.StagingError});
		if (Data.Package->GetPackagePathIdentity() != Data.Identity)
			return FinishFailure(Fail(PackageSaveErrors::StaleData, "Package changed while saving."));
		Data.bCommitting = true;
		auto Result = Data.Write->Commit();
		Data.bCommitting = false;
		if (!Result) return FinishFailure(std::move(Result));
		Data.bCommitted = true;
		return Result;
	}
	auto FPackageSaveOperation::RollbackCommit() -> FPackageWriteResult
	{
		check(IsInGameThread());
		auto& Data = *State;
		if (!Data.bCommitted) return Data.Result.value_or(FPackageWriteResult{});
		auto Result = Data.Write->Rollback();
		Data.bCommitted = false;
		if (Result) Result = Fail(PackageSaveErrors::Cancelled, "Package commit rolled back.");
		Data.Result = std::move(Result);
		return *Data.Result;
	}
	auto FPackageSaveOperation::FinalizeCommit() -> FPackageWriteResult
	{
		check(IsInGameThread());
		auto& Data = *State;
		if (Data.Result) return *Data.Result;
		if (!Data.bCommitted) return Fail(PackageSaveErrors::Busy, "No committed package to finalize.");
		Data.Result = Data.Write->Finalize();
		Data.bCommitted = false;
		Data.NotifySaved();
		Data.Cleanup();
		return *Data.Result;
	}
	auto FPackageSaveOperation::Complete() -> FPackageWriteResult
	{
		auto Result = CommitStaged();
		return Result && !State->Result ? FinalizeCommit() : Result;
	}
	auto FPackageSaveOperation::WaitAndComplete() -> FPackageWriteResult
	{
		check(IsInGameThread());
		if (State->Worker) State->Worker->Wait();
		return Complete();
	}
	auto FPackageSaveOperation::Cancel() -> FPackageWriteResult
	{
		check(IsInGameThread());
		if (State->Result) return *State->Result;
		if (State->bCommitting || State->bCommitted) return Fail(PackageSaveErrors::Busy, "Commit has already started.");
		if (State->Worker) State->Worker->Wait();
		State->Cleanup();
		State->Result = Fail(PackageSaveErrors::Cancelled, "Save cancelled before publication.");
		return *State->Result;
	}
	auto DPackage::Save(const FPackageSaveOptions& Options) -> FPackageWriteResult
	{
		std::optional<UnifiedError::FError> Error;
		auto Operation = FPackageSaveOperation::Begin(this, Options, &Error, false);
		return Operation ? Operation->WaitAndComplete() : FPackageWriteResult{.Error = std::move(Error)};
	}
	auto FSavePackageContext::SaveAsync(DPackage* Package) const -> Tasks::TTask<FPackageWriteResult>
	{
		if (auto Admission = PackageSavePrivate::CheckAsyncAdmission(); !Admission)
			return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Admission.error())});
		std::optional<UnifiedError::FError> Error;
		if (!Writer || Writer == GetFilePackageWriter())
		{
			std::vector<FPackageWriteFile> Files;
			auto Operation = FPackageSaveOperation::Prepare(Package, *this, &Error, Files, true);
			if (!Operation) return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Error)});
			if (Options.IsCancellationRequested && Options.IsCancellationRequested())
				return Tasks::MakeCompletedTask(Fail(PackageSaveErrors::Cancelled, "Save cancelled before submission."));
			std::vector<std::filesystem::path> Paths;
			for (const auto& File : Files) Paths.push_back(File.Replacement.Destination);
			auto Access = FPackageFileAccess::TryAcquire(Paths, true);
			if (!Access) return Tasks::MakeCompletedTask(Fail(PackageSaveErrors::Busy, "Package output is in use."));

			auto Result = std::make_shared<FPackageWriteResult>();
			Tasks::TTask<FPackageWriteResult> Task;
			auto Submitted = PackageSavePrivate::SubmitAsyncSaveTask(Operation->GetDetachedBytes(),
				[Files = std::move(Files), Access = std::move(Access), Result] {
					*Result = WritePackageFilesDirect(Files);
				},
				[&](const Tasks::FTask& Disk, const auto&) {
					Task = Tasks::Launch("Package.WriteResult", [Result] { return std::move(*Result); },
						Disk, Tasks::ETaskPriority::Inline);
					return Tasks::FTask(Task);
				}, {});
			if (!Submitted) return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Submitted.error())});
			++SavePublicationDepth;
			struct FScope { ~FScope() { --SavePublicationDepth; } } Scope;
			Operation->State->NotifySaved();
			return Task;
		}
		std::shared_ptr<FPackageSaveOperation> Operation = FPackageSaveOperation::Begin(Package, *this, &Error, false, true);
		if (!Operation) return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Error)});
		auto Submitted = PackageSavePrivate::SubmitTypedAsyncSave<FPackageWriteResult>(Operation->GetDetachedBytes(),
			[Operation] { Operation->StageDetached(); },
			[Operation, IsCancellationRequested = Options.IsCancellationRequested]() mutable {
				const bool bCancelled = IsCancellationRequested && IsCancellationRequested();
				auto Result = bCancelled ? Operation->Cancel() : Operation->Complete();
				Operation.reset();
				return Result;
			});
		if (!Submitted) return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Submitted.error())});
		return std::move(*Submitted);
	}
}
