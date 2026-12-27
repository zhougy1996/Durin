#include "DObject/PackagePersistence.h"
#include "Profiling/Profiling.h"
#include "Misc/PackageFilePath.h"
#include "Misc/FileHelper.h"
#include "DObject/PackageSaveOperation.h"
#include "CoreGlobals.h"
#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FilePublication.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	namespace
	{
		struct FAsyncSaveState
		{
			uint64 Bytes;
			const DPackage* Package;
			Tasks::FTask Disk;
			Tasks::FTask Completion;
		};
		FPackageDestinationResolver DestinationResolver;
		std::unordered_set<const DPackage*> PreparingPackages;
		auto Reject(std::optional<UnifiedError::FError>* OutError, UnifiedError::FError Error) -> bool
		{ if (OutError) *OutError = std::move(Error); return false; }
		auto Fail(UnifiedError::FErrorId Error, std::string Message) -> FSavePackageResult
		{ return {.Error = UnifiedError::FError{Error, std::move(Message)}}; }
		std::mutex AsyncSaveMutex;
		std::vector<FAsyncSaveState> AsyncSaves;
		bool bAcceptAsyncSaves = true;
		bool bDrainingSaves = false;
		thread_local bool bExecutingSaveWrite = false;
		constexpr uint32 AsyncSaveMaxOperations = 64;
		constexpr uint64 AsyncSaveMaxBytes = 256ull * 1024 * 1024;
		auto SnapshotSaves() -> std::vector<FAsyncSaveState>
		{ std::lock_guard Lock(AsyncSaveMutex); return AsyncSaves; }
		auto IsCompletingSave() -> bool
		{
			std::lock_guard Lock(AsyncSaveMutex);
			return std::ranges::any_of(AsyncSaves, [](const auto& Save) { return !Save.Completion.IsAwaitable(); });
		}
	}
	namespace PackageSavePrivate
	{
		auto CheckAsyncAdmission(uint64 Bytes, Tasks::FTask* Blocker, const DPackage* Package) -> FSavePackageResult
		{
			check(IsInGameThread());
			if (Blocker) *Blocker = {};
			PollAsyncSaves();
			if (!bAcceptAsyncSaves || !IsTaskSchedulerRunning()
				|| !IsGameThreadAcceptingTasks())
				return {.Error = UnifiedError::FError{PackageSaveErrors::ShuttingDown, "Async saves require an accepting GameThread executor."}};
			if (IsCompletingSave() || bDrainingSaves) return {.Error = UnifiedError::FError{PackageSaveErrors::Busy, "Async save submission during publication or drain is unsupported."}};
			if (Bytes > AsyncSaveMaxBytes)
				return Fail(PackageSaveErrors::TooLarge, "The captured package exceeds the asynchronous byte limit.");
			uint64 Retained = 0;
			std::lock_guard Lock(AsyncSaveMutex);
			for (const auto& Save : AsyncSaves)
			{
				if (Package && Package == Save.Package)
				{
					if (Blocker) *Blocker = Save.Completion;
					return Fail(PackageSaveErrors::Busy, "This package already has a pending save.");
				}
				Retained += Save.Bytes;
			}
			if (AsyncSaves.size() >= AsyncSaveMaxOperations || Retained == AsyncSaveMaxBytes || Bytes > AsyncSaveMaxBytes - Retained)
			{
				if (Blocker) *Blocker = AsyncSaves.front().Completion;
				return Fail(PackageSaveErrors::Busy, "Async save capacity is exhausted.");
			}
			return {};
		}
		auto PollAsyncSaves() -> void
		{
			check(IsInGameThread());
			std::lock_guard Lock(AsyncSaveMutex);
			std::erase_if(AsyncSaves, [](const auto& Save) { return Save.Completion.IsCompleted(); });
		}
		auto SetAsyncSaveAdmission(bool bAccepting) -> void
		{ if (GIsGameThreadIdInitialized) check(IsInGameThread()); bAcceptAsyncSaves = bAccepting; }
	}
	auto DPackage::HasAsyncFileWrites() -> bool
	{
		for (const auto& Save : SnapshotSaves()) if (!Save.Disk.IsCompleted()) return true;
		return false;
	}
	auto DPackage::WaitForAsyncFileWrites() -> void
	{
		requiref(!bExecutingSaveWrite, "A package write cannot wait for itself.");
		for (const auto& Save : SnapshotSaves())
			Save.Disk.Wait(std::numeric_limits<double>::infinity());
	}
	auto DPackage::DrainAsyncSaves(std::optional<UnifiedError::FError>* OutError) -> bool
	{
		if (OutError) OutError->reset();
		// Configuration-only tools may shut down before creating a GameThread.
		if (!GIsGameThreadIdInitialized && SnapshotSaves().empty()) return true;
		if (!GIsGameThreadIdInitialized || !IsInGameThread() || IsCompletingSave() || bDrainingSaves)
			return Reject(OutError, UnifiedError::FError{PackageSaveErrors::Busy, "Save publication drain requires a non-reentrant GameThread caller."});
		bDrainingSaves = true;
		struct FScope { ~FScope() { bDrainingSaves = false; } } Scope;
		const auto Cutoff = SnapshotSaves();
		for (const auto& Save : Cutoff)
			Save.Disk.Wait(std::numeric_limits<double>::infinity());
		for (const auto& Save : Cutoff)
		{
			// The timed overload uses targeted retraction even with an infinite deadline.
			// A save drain must keep unrelated named-thread work queued.
			Save.Completion.Wait(std::numeric_limits<double>::infinity());
		}
		PackageSavePrivate::PollAsyncSaves();
		return true;
	}
	auto SetPackageDestinationResolver(FPackageDestinationResolver Resolver) -> void
	{
		check(IsInGameThread());
		DestinationResolver = std::move(Resolver);
	}
	auto FPackageSaveOperation::Stage() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Stage");
		StageResult = Write->Stage();
	}

	auto FPackageSaveOperation::NotifySaved() -> void
	{
		if (!bAuthoredSave || !Package.IsValid() || Package->GetPackagePathIdentity() != Identity) return;
		Package->RecordDiskExports(std::move(DiskExports), MainDigest, Package->GetPackageFlags());
		if (!Context.Options.bKeepDirty) Package->ClearDirty();
		OnPackageSaved().Broadcast(*Package);
	}

	FPackageSaveOperation::~FPackageSaveOperation()
	{
		check(IsInGameThread());
		if (bCommitted) (void)Write->Rollback();
		if (bRestoreDirtyOnFailure && Package.IsValid()) Package->SetDirtyFlag(true);
	}

	auto FPackageSaveOperation::Commit(FFilePublicationStamp* Stamp) -> FSavePackageResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Commit");
		if (!StageResult) return std::move(StageResult);
		if (!Package.IsValid() || Package->IsGarbage() || Package->IsGraphPrivate() || Package->GetPackagePathIdentity() != Identity)
			return Fail(PackageSaveErrors::StaleData, "Package changed while saving.");
		if (!bRetiringPrevious && PackageFiles::CheckAlternate(Context.Options.Destination))
			return Fail(PackageSaveErrors::StaleData, "Alternate package path changed while saving.");
		auto Result = Write->Commit();
		if (!Result) return Result;
		bCommitted = true;
		if (Stamp)
		{
			std::optional<FFileSystemError> InspectionError;
			if (!FFilePublicationStamp::Inspect(Context.Options.Destination, *Stamp, &InspectionError) || !Stamp->Exists)
			{
				auto Error = InspectionError ? ToError(*InspectionError)
					: UnifiedError::FError{PackageWriteErrors::StaleData, "Committed package disappeared."};
				Result = Write->Rollback();
				bCommitted = false;
				if (Result.Error) Error.PushContext("rollback error", Result.Error->ToString());
				Result.Error = std::move(Error);
				*Stamp = {};
				return Result;
			}
			// Retain the writer lease while listeners observe this committed image.
			NotifySaved();
		}
		Result = Write->Finalize();
		bCommitted = false;
		if (!Stamp) NotifySaved();
		return Result;
	}

	auto FPackageSaveOperation::Complete(FFilePublicationStamp* Stamp) -> FSavePackageResult
	{
		check(IsInGameThread());
		FSavePackageResult Result;
		try { Result = Commit(Stamp); }
		catch (const std::exception& Error)
		{
			auto Failure = UnifiedError::FError{PackageWriteErrors::IoError, Error.what()};
			if (bCommitted)
			{
				Result = Write->Rollback();
				bCommitted = false;
				if (Stamp) *Stamp = {};
				if (Result.Error) Failure.PushContext("rollback error", Result.Error->ToString());
			}
			else Result.State = Stamp && Stamp->Exists ? EPackageWriteState::Committed : EPackageWriteState::Unknown;
			Result.Error = std::move(Failure);
		}
		if (std::exchange(bRestoreDirtyOnFailure, false) && Result.State != EPackageWriteState::Committed && Package.IsValid())
			Package->SetDirtyFlag(true);
		return Result;
	}

	auto FPackageSaveOperation::QueueStage(std::shared_ptr<FPackageSaveOperation> Operation, Tasks::FTask* Blocker)
		-> std::expected<Tasks::FTask, FSavePackageResult>
	{
		if (auto Ready = PackageSavePrivate::CheckAsyncAdmission(Operation->DetachedBytes, Blocker, Operation->Package.Get()); !Ready)
		{
			if (Blocker && Blocker->IsValid()) Operation->ProtectCapturedEdits();
			return std::unexpected(std::move(Ready));
		}
		{ std::lock_guard Lock(AsyncSaveMutex); AsyncSaves.reserve(AsyncSaves.size() + 1); }
		Tasks::FTaskEvent Disk("Package.WriteComplete");
		if (!GetAsyncFileIOThreadPool().Enqueue("Package.Write", [Disk, Operation = std::move(Operation)]() mutable noexcept {
			bExecutingSaveWrite = true;
			Operation->Stage();
			Operation.reset();
			bExecutingSaveWrite = false;
			Disk.Trigger();
		}))
		{
			Disk.Trigger();
			return std::unexpected(Fail(PackageSaveErrors::ShuttingDown, "File I/O pool is closed."));
		}
		return Tasks::FTask(Disk);
	}

	auto FPackageSaveOperation::OnSubmitted(Tasks::FTask Disk, Tasks::FTask Completion) -> void
	{
		check(IsInGameThread());
		{
			std::lock_guard Lock(AsyncSaveMutex);
			DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Admit");
			AsyncSaves.push_back({DetachedBytes, Package.Get(), std::move(Disk), std::move(Completion)});
			// Completed entries are reclaimed at admission, poll or drain.
			DURIN_PROFILE_CPU_ZONE_TEXT([] {
				uint64 Retained = 0;
				uint64 Pending = 0;
				size_t Count = 0;
				for (const auto& Save : AsyncSaves)
				{
					Retained += Save.Bytes;
					if (Save.Completion.IsCompleted()) continue;
					Pending += Save.Bytes;
					++Count;
				}
				return std::format("pending={} bytes={} retained={} charged={}", Count, Pending, AsyncSaves.size(), Retained);
			}());
		}
		ProtectCapturedEdits();
	}

	auto FPackageSaveOperation::ProtectCapturedEdits() -> void
	{
		if (!bAuthoredSave || Context.Options.bKeepDirty) return;
		bRestoreDirtyOnFailure = Package->IsDirty();
		Package->ClearDirty();
		Context.Options.bKeepDirty = true;
	}

	auto FPackageSaveOperation::Prepare(DPackage* InPackage, FSavePackageContext InContext,
		ObjectPackage::FPackageMetadata* Registry) -> FSavePackageResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Prepare");
		check(IsInGameThread());
		if (!InPackage || !InPackage->IsAssetPackage() || InPackage->IsGraphPrivate())
			return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPackageType, "A live persistent package is required."}};
		if (!PreparingPackages.insert(InPackage).second)
			return {.Error = UnifiedError::FError{PackageSaveErrors::Busy, "Package preparation is already running."}};
		struct FPreparationGuard
		{
			const DPackage* Package;
			~FPreparationGuard() { PreparingPackages.erase(Package); }
		} Guard{InPackage};
		Package.Reset(InPackage);
		for (DObject* Asset : InPackage->GetTopLevelAssets()) Exports.emplace_back(Asset);
		Context = std::move(InContext);
		const auto& Options = Context.Options;
		FFileReplacement MainFile, BulkFile;
		FFilePublicationStamp MainStamp, BulkStamp;
		FByteBuffer Bytes, Bulk;
		Identity = InPackage->GetPackagePathIdentity();
		bAuthoredSave = !Options.Capture.bCooking && !Options.Capture.PropertyFilter
			&& (!Options.Capture.SaveOverrides || Options.Capture.SaveOverrides->IsEmpty());
		auto Resolver = DestinationResolver;
		MainFile.Destination = Options.Destination.empty() && Resolver ? Resolver(*InPackage) : Options.Destination;
		if (MainFile.Destination.empty() || !PackageFiles::IsPackage(MainFile.Destination))
			return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPath, "An explicit package destination or configured resolver is required."}};
		std::error_code Ec;
		MainFile.Destination = std::filesystem::absolute(MainFile.Destination, Ec).lexically_normal();
		if (Ec) return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPath, Ec.message()}};
		auto ReadAccess = FPackageFileAccess::TryReadPackage(MainFile.Destination);
		if (!ReadAccess) return {.Error = UnifiedError::FError{PackageSaveErrors::Busy, "Package output is being written."}};
		BulkFile.Destination = PackageFiles::Bulk(MainFile.Destination);
		std::optional<FFileSystemError> InspectionError;
		if (!FFilePublicationStamp::Inspect(MainFile.Destination, MainStamp, &InspectionError)
			|| !FFilePublicationStamp::Inspect(BulkFile.Destination, BulkStamp, &InspectionError))
			return {.Error = ToError(*InspectionError)};
		ObjectPackage::FLinkerTables Linker;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Capture");
			if (auto Capture = Context.Capture(InPackage, Linker, bAuthoredSave ? &DiskExports : nullptr); !Capture)
				return {.Error = ToError(Capture.error())};
		}
		if (PackageFiles::ParseExtension(MainFile.Destination.extension().generic_string()) != PackageExtension(Linker.Metadata.Summary.PackageFlags))
			return Fail(PackageSaveErrors::InvalidPackageType, "Package extension does not match captured package flags.");
		// The writer rebuilds the canonical name table from the captured values.
		Linker.Names.clear();
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Encode");
			if (auto Encoded = ObjectPackage::WritePackage(Linker, Bytes, Bulk, Registry); !Encoded)
				return {.Error = ObjectPackage::ToError(Encoded)};
		}
		Context.Options.Destination = MainFile.Destination;
		if (InPackage->GetPackagePathIdentity() != Identity)
			return {.Error = UnifiedError::FError{PackageSaveErrors::StaleData, "Package changed during capture."}};
		const std::string Suffix = ".package-save-" + FGuid::NewGuid().ToString();
		MainFile.Staged = MainFile.Destination.string() + Suffix + ".stage.tmp";
		MainFile.Backup = MainFile.Destination.string() + Suffix + ".backup.tmp";
		BulkFile.Backup = BulkFile.Destination.string() + Suffix + ".backup.tmp";
		if (!Bulk.empty()) BulkFile.Staged = BulkFile.Destination.string() + Suffix + ".stage.tmp";
		MainDigest = FXxHash128::HashBuffer(Bytes);
		DetachedBytes = Bytes.size() + Bulk.size();
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("bytes={}", DetachedBytes));
		std::vector<FPackageWriteFile> Files;
		FFileReplacement Previous;
		Previous.Destination = PackageFiles::Alternate(MainFile.Destination);
		FFilePublicationStamp PreviousStamp;
		if (!FFilePublicationStamp::Inspect(Previous.Destination, PreviousStamp, &InspectionError))
			return {.Error = ToError(*InspectionError)};
		if (PreviousStamp.Exists && MainStamp.Exists)
			return Fail(PackageSaveErrors::InvalidPath, "Conflicting or stale package paths: "
				+ MainFile.Destination.generic_string() + " and " + Previous.Destination.generic_string());
		if (PreviousStamp.Exists)
		{
			const auto Digest = FFileHelper::HashFileXx128(Previous.Destination);
			if (!Digest || *Digest != InPackage->GetDiskImageDigest())
				return Fail(PackageSaveErrors::StaleData, "Cannot retire an unowned or changed package file.");
			bRetiringPrevious = true;
			Previous.Backup = Previous.Destination.string() + Suffix + ".backup.tmp";
			Files.push_back({std::move(Previous), PreviousStamp, {}});
		}
		Files.push_back({std::move(BulkFile), BulkStamp, std::move(Bulk)});
		Files.push_back({std::move(MainFile), MainStamp, std::move(Bytes)});
		Write = Context.BeginWrite(std::move(Files));
		return {};
	}

	auto DPackage::Save(const FPackageSaveOptions& Options) -> FSavePackageResult
	{
		return FSavePackageContext{Options}.Save(this);
	}
	auto FSavePackageContext::Save(DPackage* Package) const -> FSavePackageResult
	{
		FPackageSaveOperation Operation;
		if (auto Ready = Operation.Prepare(Package, *this); !Ready) return Ready;
		Operation.Stage();
		return Operation.Complete();
	}
	auto FSavePackageContext::SaveAsync(DPackage* Package) const -> Tasks::TTask<FSavePackageResult>
	{
		if (auto Ready = PackageSavePrivate::CheckAsyncAdmission(0, nullptr, Package); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		auto Operation = std::make_shared<FPackageSaveOperation>();
		if (auto Ready = Operation->Prepare(Package, *this); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		return FPackageSaveOperation::Launch(Operation);
	}
}
