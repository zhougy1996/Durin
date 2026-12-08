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
	namespace
	{
		struct FPackageSaveOperation
		{
			TStrongObjectPtr<DPackage> Package;
			std::vector<FStrongObjectPtr> Exports;
			std::vector<FObjectKey> DiskExports;
			FXxHash128 MainDigest{};
			FPackagePath Identity;
			uint64 DetachedBytes = 0;
			FSavePackageContext Context;
			std::unique_ptr<IPackageWriteOperation> Write;
			std::optional<UnifiedError::FError> StagingError;
			bool bCommitted = false;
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
			~FPackageSaveOperation()
			{
				check(IsInGameThread());
				if (bCommitted) (void)Write->Rollback();
			}
			auto Complete() -> FPackageWriteResult
			{
				check(IsInGameThread());
				if (StagingError) return {.Error = std::move(StagingError)};
				if (Package->GetPackagePathIdentity() != Identity)
					return Fail(PackageSaveErrors::StaleData, "Package changed while saving.");
				auto Result = Write->Commit();
				if (!Result) return Result;
				bCommitted = true;
				Result = Write->Finalize();
				bCommitted = false;
				NotifySaved();
				return Result;
			}
		};
		auto PreparePackageSave(DPackage* Package, const FSavePackageContext& Context,
			std::optional<UnifiedError::FError>& OutError, std::vector<FPackageWriteFile>& Files, bool bDirect)
			-> std::unique_ptr<FPackageSaveOperation>
		{
			const auto& Options = Context.Options;
			check(IsInGameThread());
			if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
			{ OutError = UnifiedError::FError{PackageSaveErrors::InvalidPackageType, "A live persistent package is required."}; return {}; }
			if (!PreparingPackages.insert(Package).second)
			{ OutError = UnifiedError::FError{PackageSaveErrors::Busy, "Package preparation is already running."}; return {}; }
			struct FPreparationGuard
			{
				const DPackage* Package;
				~FPreparationGuard() { PreparingPackages.erase(Package); }
			} Guard{Package};
			auto Operation = std::make_unique<FPackageSaveOperation>();
			Operation->Package = Package;
			for (DObject* Asset : Package->GetTopLevelAssets()) Operation->Exports.emplace_back(Asset);
			Operation->Context = Context;
			FFileReplacement MainFile, BulkFile;
			FFilePublicationStamp MainStamp, BulkStamp;
			FByteBuffer Bytes, Bulk;
			Operation->Identity = Package->GetPackagePathIdentity();
			Operation->bAuthoredSave = !Options.Capture.bCooking && !Options.Capture.PropertyFilter
				&& (!Options.Capture.SaveOverrides || Options.Capture.SaveOverrides->IsEmpty());
			auto Resolver = DestinationResolver;
			MainFile.Destination = Options.Destination.empty() && Resolver ? Resolver(*Package) : Options.Destination;
			if (MainFile.Destination.empty() || MainFile.Destination.extension() != ".dasset")
			{ OutError = UnifiedError::FError{PackageSaveErrors::InvalidPath, "An explicit .dasset destination or configured resolver is required."}; return {}; }
			std::error_code Ec;
			MainFile.Destination = std::filesystem::absolute(MainFile.Destination, Ec).lexically_normal();
			if (Ec) { OutError = UnifiedError::FError{PackageSaveErrors::InvalidPath, Ec.message()}; return {}; }
			auto ReadAccess = FPackageFileAccess::TryReadPackage(MainFile.Destination);
			if (!ReadAccess) { OutError = UnifiedError::FError{PackageSaveErrors::Busy, "Package output is being written."}; return {}; }
			BulkFile.Destination = MainFile.Destination;
			BulkFile.Destination.replace_extension(".dbulk");
			std::optional<FFileSystemError> InspectionError;
			if (!bDirect && (!FFilePublicationStamp::Inspect(MainFile.Destination, MainStamp, &InspectionError)
				|| !FFilePublicationStamp::Inspect(BulkFile.Destination, BulkStamp, &InspectionError)))
			{ OutError = ToError(*InspectionError); return {}; }
			ObjectPackage::FLinkerTables Linker;
			const auto CaptureResult = Operation->Context.Capture(Package, Linker, ObjectPackage::DastV12FormatVersion, &Operation->DiskExports);
			if (!CaptureResult)
			{
				OutError = ToError(CaptureResult.error());
				return {};
			}
			ObjectPackage::FPackageWriterResult Diagnostic;
			if (!(Diagnostic = ObjectPackage::WritePackage(Linker, Bytes, Bulk)))
			{ OutError = ObjectPackage::ToError(Diagnostic); return {}; }
			if (Package->GetPackagePathIdentity() != Operation->Identity)
			{ OutError = UnifiedError::FError{PackageSaveErrors::StaleData, "Package changed during capture."}; return {}; }
			if (!bDirect)
			{
				const std::string Suffix = ".package-save-" + FGuid::NewGuid().ToString();
				MainFile.Staged = MainFile.Destination.string() + Suffix + ".stage.tmp";
				MainFile.Backup = MainFile.Destination.string() + Suffix + ".backup.tmp";
				BulkFile.Backup = BulkFile.Destination.string() + Suffix + ".backup.tmp";
				if (!Bulk.empty()) BulkFile.Staged = BulkFile.Destination.string() + Suffix + ".stage.tmp";
			}
			Operation->MainDigest = FXxHash128::HashBuffer(Bytes);
			Operation->DetachedBytes = Bytes.size() + Bulk.size();
			Files.push_back({std::move(BulkFile), BulkStamp, std::move(Bulk)});
			Files.push_back({std::move(MainFile), MainStamp, std::move(Bytes)});
			return Operation;
		}
	}
	auto DPackage::Save(const FPackageSaveOptions& Options) -> FPackageWriteResult
	{
		std::optional<UnifiedError::FError> Error;
		std::vector<FPackageWriteFile> Files;
		auto Operation = PreparePackageSave(this, FSavePackageContext{Options}, Error, Files, false);
		if (!Operation) return {.Error = std::move(Error)};
		Operation->Write = Operation->Context.BeginWrite(std::move(Files));
		Operation->Stage();
		return Operation->Complete();
	}
	auto FSavePackageContext::SaveAsync(DPackage* Package) const -> Tasks::TTask<FPackageWriteResult>
	{
		if (auto Admission = PackageSavePrivate::CheckAsyncAdmission(); !Admission)
			return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Admission.error())});
		std::optional<UnifiedError::FError> Error;
		const bool bDirect = !Writer || Writer == GetFilePackageWriter();
		std::vector<FPackageWriteFile> Files;
		auto Prepared = PreparePackageSave(Package, *this, Error, Files, bDirect);
		if (!Prepared) return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Error)});
		if (bDirect)
		{
			std::vector<std::filesystem::path> Paths;
			for (const auto& File : Files) Paths.push_back(File.Replacement.Destination);
			auto Access = FPackageFileAccess::TryAcquire(Paths, true);
			if (!Access) return Tasks::MakeCompletedTask(Fail(PackageSaveErrors::Busy, "Package output is in use."));

			auto Result = std::make_shared<FPackageWriteResult>();
			Tasks::TTask<FPackageWriteResult> Task;
			auto Submitted = PackageSavePrivate::SubmitAsyncSaveTask(Prepared->DetachedBytes,
				[Files = std::move(Files), Access = std::move(Access), Result] {
					*Result = WritePackageFilesDirect(Files);
				},
				[&](const Tasks::FTask& Disk, const auto&) {
					Task = Tasks::Launch("Package.WriteResult", [Result] { return std::move(*Result); },
						Disk, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
					return Tasks::FTask(Task);
				}, {});
			if (!Submitted) return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Submitted.error())});
			++SavePublicationDepth;
			struct FScope { ~FScope() { --SavePublicationDepth; } } Scope;
			Prepared->NotifySaved();
			return Task;
		}
		Prepared->Write = Prepared->Context.BeginWrite(std::move(Files));
		std::shared_ptr<FPackageSaveOperation> Operation = std::move(Prepared);
		auto Submitted = PackageSavePrivate::SubmitTypedAsyncSave<FPackageWriteResult>(Operation->DetachedBytes,
			[Operation] { Operation->Stage(); },
			[Operation]() mutable {
				auto Result = Operation->Complete();
				Operation.reset();
				return Result;
			});
		if (!Submitted) return Tasks::MakeCompletedTask(FPackageWriteResult{.Error = std::move(Submitted.error())});
		return std::move(*Submitted);
	}
}
