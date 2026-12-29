#include "DObject/PackagePersistence.h"
#include "Profiling/Profiling.h"
#include "Misc/PackageFilePath.h"
#include "Misc/FileHelper.h"
#include "DObject/PackageSavePolicy.h"
#include "DObject/PackageSaveQueue.h"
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
		FAsyncSaveLimits Limits;
		auto SnapshotSaves() -> std::vector<FAsyncSaveState>
		{ std::lock_guard Lock(AsyncSaveMutex); return AsyncSaves; }
		auto IsCompletingSave() -> bool
		{
			std::lock_guard Lock(AsyncSaveMutex);
			return std::ranges::any_of(AsyncSaves, [](const auto& Save) { return !Save.Completion.IsAwaitable(); });
		}
	}
	auto DPackage::OpenAsyncSaves(FAsyncSaveLimits InLimits) -> void
	{
		if (GIsGameThreadIdInitialized) check(IsInGameThread());
		requiref(InLimits.MaxOperations && InLimits.MaxBytes, "Async save limits must be positive.");
		Limits = InLimits;
		bAcceptAsyncSaves = true;
	}

	auto DPackage::CloseAsyncSaves() -> void
	{
		if (GIsGameThreadIdInitialized) check(IsInGameThread());
		bAcceptAsyncSaves = false;
	}

	auto DPackage::PollAsyncSaves() -> void
	{
		check(IsInGameThread());
		std::lock_guard Lock(AsyncSaveMutex);
		std::erase_if(AsyncSaves, [](const auto& Save) { return Save.Completion.IsCompleted(); });
	}

	namespace
	{
		struct FDeferred { Tasks::FTask Blocker; };
		struct FAccepted
		{
			Tasks::FTask Disk;
			Tasks::TTask<FSavePackageResult> Completion;
		};
		using FAdmissionFailure = std::variant<FDeferred, FSavePackageResult>;

		auto CheckAdmission(const DPackage* Package, uint64 Bytes = 0) -> std::optional<FAdmissionFailure>
		{
			DPackage::PollAsyncSaves();
			if (!bAcceptAsyncSaves || !IsTaskSchedulerRunning() || !IsGameThreadAcceptingTasks())
				return Fail(PackageSaveErrors::ShuttingDown, "Async saves require an accepting GameThread executor.");
			if (IsCompletingSave() || bDrainingSaves)
				return Fail(PackageSaveErrors::Busy, "Async save submission during publication or drain is unsupported.");
			if (Bytes > Limits.MaxBytes)
				return Fail(PackageSaveErrors::TooLarge, "The captured package exceeds the asynchronous byte limit.");
			uint64 Retained = 0;
			std::lock_guard Lock(AsyncSaveMutex);
			for (const auto& Save : AsyncSaves)
			{
				if (Package == Save.Package) return FDeferred{Save.Completion};
				Retained += Save.Bytes;
			}
			if (AsyncSaves.size() >= Limits.MaxOperations || Retained >= Limits.MaxBytes || Bytes > Limits.MaxBytes - Retained)
				return FDeferred{AsyncSaves.front().Completion};
			return {};
		}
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
		PollAsyncSaves();
		return true;
	}
	auto SetPackageDestinationResolver(FPackageDestinationResolver Resolver) -> void
	{
		check(IsInGameThread());
		DestinationResolver = std::move(Resolver);
	}
	namespace
	{
		class FSaveContext final
		{
		public:
			~FSaveContext();
			auto Prepare(DPackage* InPackage, const FPackageSaveOptions& Options) -> FSavePackageResult;
			auto InnerSave() -> void;
			auto EndSave() -> FSavePackageResult;
			auto OnSubmitted(Tasks::FTask Disk, Tasks::FTask Completion) -> void;
			auto ProtectCapturedEdits() -> void;

			TStrongObjectPtr<DPackage> Package;
			std::shared_ptr<IPackageSavePolicy> Policy;
			uint64 DetachedBytes = 0;

		private:
			auto NotifySaved() -> void;
			auto Commit() -> FSavePackageResult;
			std::vector<TStrongObjectPtr<DObject>> Exports;
			FPackageExportSnapshot DiskExports;
			FXxHash128 MainDigest{};
			FPackagePath Identity;
			std::filesystem::path Destination;
			std::optional<FCommittedPackage> Revision;
			std::shared_ptr<IPackageWriter> Writer;
			std::unique_ptr<IPackageWriteOperation> Write;
			FSavePackageResult StageResult;
			bool bRetiringPrevious = false;
			bool bAuthoredSave = false;
			bool bKeepDirty = false;
			bool bProtected = false;
			bool bRestoreDirtyOnFailure = false;
		};
	}

	auto FSaveContext::InnerSave() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Stage");
		try { StageResult = Write->Stage(); }
		catch (const std::exception& Error) { StageResult = Fail(PackageWriteErrors::IoError, Error.what()); }
	}

	auto FSaveContext::NotifySaved() -> void
	{
		if (!bAuthoredSave || !Package.IsValid() || Package->GetPackagePathIdentity() != Identity) return;
		Package->RecordDiskExports(std::move(DiskExports), MainDigest, Package->GetPackageFlags());
		if (!bKeepDirty && !bProtected) Package->ClearDirty();
		OnPackageSaved().Broadcast(*Package);
	}

	FSaveContext::~FSaveContext()
	{
		check(IsInGameThread());
		if (bRestoreDirtyOnFailure && Package.IsValid()) Package->SetDirtyFlag(true);
	}

	auto FSaveContext::Commit() -> FSavePackageResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Commit");
		if (!StageResult) return std::move(StageResult);
		if (Policy)
			if (auto Ready = Policy->ValidateDestination(Revision->Metadata, Destination); !Ready) return Ready;
		if (!Package.IsValid() || Package->IsGarbage() || Package->IsGraphPrivate() || Package->GetPackagePathIdentity() != Identity)
			return Fail(PackageSaveErrors::StaleData, "Package changed while saving.");
		if (!bRetiringPrevious && PackageFiles::CheckAlternate(Destination))
			return Fail(PackageSaveErrors::StaleData, "Alternate package path changed while saving.");
		auto Result = Write->Commit();
		if (!Result) return Result;
		if (Policy)
		{
			std::optional<FFileSystemError> InspectionError;
			if (!FFilePublicationStamp::Inspect(Destination, Revision->Stamp, &InspectionError) || !Revision->Stamp.Exists)
			{
				auto Error = InspectionError ? ToError(*InspectionError)
					: UnifiedError::FError{PackageWriteErrors::StaleData, "Committed package disappeared."};
				Result = Write->Rollback();
				if (Result.Error) Error.PushContext("rollback error", Result.Error->ToString());
				Result.Error = std::move(Error);
				return Result;
			}
		}

		// Once observers can see this revision a listener failure cannot undo it.
		std::optional<UnifiedError::FError> PublicationError;
		auto Observe = [&](auto&& Callback) {
			try { Callback(); }
			catch (const std::exception& Error)
			{
				if (PublicationError) PublicationError->PushContext("additional publication error", Error.what());
				else PublicationError.emplace(PackageSaveErrors::PublicationFailed, Error.what());
			}
		};
		// Asset listeners observe the revision under the writer lease.
		if (Policy) Observe([&] { NotifySaved(); });
		Result = Write->Finalize();
		if (Policy) Observe([&] { Policy->Publish(Package.Get(), Destination, std::move(*Revision)); });
		else Observe([&] { NotifySaved(); });
		if (PublicationError)
		{
			if (Result.Error) Result.Error->PushContext("publication error", PublicationError->ToString());
			else Result.Error = std::move(PublicationError);
		}
		return Result;
	}

	auto FSaveContext::EndSave() -> FSavePackageResult
	{
		check(IsInGameThread());
		FSavePackageResult Result;
		try { Result = Commit(); }
		catch (const std::exception& Error)
		{
			Result = Fail(PackageWriteErrors::IoError, Error.what());
			Result.State = EPackageWriteState::Unknown;
		}
		if (std::exchange(bRestoreDirtyOnFailure, false) && Result.State != EPackageWriteState::Committed && Package.IsValid())
			Package->SetDirtyFlag(true);
		return Result;
	}

	static auto Launch(const std::shared_ptr<FSaveContext>& Save) -> std::expected<FAccepted, FAdmissionFailure>
	{
		if (auto Failure = CheckAdmission(Save->Package.Get(), Save->DetachedBytes))
			return std::unexpected(std::move(*Failure));
		{ std::lock_guard Lock(AsyncSaveMutex); AsyncSaves.reserve(AsyncSaves.size() + 1); }
		Tasks::FTaskEvent Disk("Package.WriteComplete");
		if (!GetAsyncFileIOThreadPool().Enqueue("Package.Write", [Disk, Operation = Save]() mutable noexcept {
			bExecutingSaveWrite = true;
			Operation->InnerSave();
			Operation.reset();
			bExecutingSaveWrite = false;
			Disk.Trigger();
		}))
		{
			Disk.Trigger();
			return std::unexpected(Fail(PackageSaveErrors::ShuttingDown, "File I/O pool is closed."));
		}
		Tasks::FTask DiskTask(Disk);
		auto Task = Tasks::Launch("Package.EndSave", [Save] { return Save->EndSave(); },
			DiskTask, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		Save->OnSubmitted(DiskTask, Task);
		return FAccepted{std::move(DiskTask), std::move(Task)};
	}

	auto FSaveContext::OnSubmitted(Tasks::FTask Disk, Tasks::FTask Completion) -> void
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

	auto FSaveContext::ProtectCapturedEdits() -> void
	{
		if (!bAuthoredSave || bKeepDirty || bProtected) return;
		bRestoreDirtyOnFailure = Package->IsDirty();
		Package->ClearDirty();
		bProtected = true;
	}

	auto FSaveContext::Prepare(DPackage* InPackage, const FPackageSaveOptions& Options) -> FSavePackageResult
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
		Policy = Options.Policy;
		bKeepDirty = Options.bKeepDirty;
		FFilePublicationStamp MainStamp, BulkStamp;
		FByteBuffer Bytes, Bulk;
		Identity = InPackage->GetPackagePathIdentity();
		bAuthoredSave = !Options.Capture.bCooking && !Options.Capture.ObjectFilter
			&& !Options.Capture.PropertyFilter
			&& (!Options.Capture.SaveOverrides || Options.Capture.SaveOverrides->IsEmpty());
		auto Resolver = DestinationResolver;
		Destination = Options.Destination.empty() && Resolver ? Resolver(*InPackage) : Options.Destination;
		if (Destination.empty() || !PackageFiles::IsPackage(Destination))
			return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPath, "An explicit package destination or configured resolver is required."}};
		std::error_code Ec;
		Destination = std::filesystem::absolute(Destination, Ec).lexically_normal();
		if (Ec) return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPath, Ec.message()}};
		const auto BulkDestination = PackageFiles::Bulk(Destination);
		const auto Previous = PackageFiles::Alternate(Destination);
		const std::array Paths{Destination, BulkDestination, Previous};
		auto ReadAccess = FPackageFileAccess::TryAcquire(Paths, false);
		if (!ReadAccess) return Fail(PackageSaveErrors::Busy, "Package output is being written.");
		FFilePublicationStamp PreviousStamp;
		std::optional<FFileSystemError> InspectionError;
		if (!FFilePublicationStamp::Inspect(Destination, MainStamp, &InspectionError)
			|| !FFilePublicationStamp::Inspect(BulkDestination, BulkStamp, &InspectionError)
			|| !FFilePublicationStamp::Inspect(Previous, PreviousStamp, &InspectionError))
			return {.Error = ToError(*InspectionError)};
		if (PreviousStamp.Exists)
		{
			if (MainStamp.Exists)
				return Fail(PackageSaveErrors::InvalidPath, "Conflicting or stale package paths: "
					+ Destination.generic_string() + " and " + Previous.generic_string());
			const auto Digest = FFileHelper::HashFileXx128(Previous);
			if (!Digest || *Digest != InPackage->GetDiskImageDigest())
				return Fail(PackageSaveErrors::StaleData, "Cannot retire an unowned or changed package file.");
			bRetiringPrevious = true;
		}
		ObjectPackage::FLinkerTables Linker;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Capture");
			if (auto Capture = CapturePackage(InPackage, Linker, Options.Mode, Options.Capture, bAuthoredSave ? &DiskExports : nullptr); !Capture)
				return {.Error = ToError(Capture.error())};
		}
		if (PackageFiles::ParseExtension(Destination.extension().generic_string()) != PackageExtension(Linker.Metadata.Summary.PackageFlags))
			return Fail(PackageSaveErrors::InvalidPackageType, "Package extension does not match captured package flags.");
		// The writer rebuilds the canonical name table from the captured values.
		Linker.Names.clear();
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Encode");
			if (Policy) Revision.emplace();
			if (auto Encoded = ObjectPackage::WritePackage(Linker, Bytes, Bulk, Revision ? &Revision->Metadata : nullptr); !Encoded)
				return {.Error = ObjectPackage::ToError(Encoded)};
		}
		if (Policy)
			if (auto Ready = Policy->ValidateMetadata(Revision->Metadata); !Ready) return Ready;
		if (InPackage->GetPackagePathIdentity() != Identity)
			return {.Error = UnifiedError::FError{PackageSaveErrors::StaleData, "Package changed during capture."}};
		MainDigest = FXxHash128::HashBuffer(Bytes);
		DetachedBytes = Bytes.size() + Bulk.size();
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("bytes={}", DetachedBytes));
		std::vector<FPackageWriteFile> Files;
		if (bRetiringPrevious) Files.push_back({Previous, PreviousStamp, std::nullopt});
		if (Bulk.empty()) Files.push_back({BulkDestination, BulkStamp, std::nullopt});
		else Files.push_back({BulkDestination, BulkStamp, std::move(Bulk)});
		Files.push_back({Destination, MainStamp, std::move(Bytes)});
		Writer = Options.Writer ? Options.Writer : GetFilePackageWriter();
		Write = Writer->Begin(std::move(Files));
		if (!Write) return Fail(PackageWriteErrors::InvalidState, "Writer did not create an operation.");
		return {};
	}

	auto DPackage::Save(const FPackageSaveOptions& Options) -> FSavePackageResult
	{
		FSaveContext Save;
		if (auto Ready = Save.Prepare(this, FPackageSaveOptions(Options)); !Ready) return Ready;
		Save.InnerSave();
		return Save.EndSave();
	}

	auto DPackage::SaveAsync(const FPackageSaveOptions& Options) -> Tasks::TTask<FSavePackageResult>
	{
		auto RejectSingle = [](FAdmissionFailure Failure) {
			if (auto* Error = std::get_if<FSavePackageResult>(&Failure))
				return Tasks::MakeCompletedTask(std::move(*Error));
			return Tasks::MakeCompletedTask(Fail(PackageSaveErrors::Busy, "Package or save capacity is busy."));
		};
		if (auto Failure = CheckAdmission(this)) return RejectSingle(std::move(*Failure));
		auto Save = std::make_shared<FSaveContext>();
		if (auto Ready = Save->Prepare(this, FPackageSaveOptions(Options)); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		auto Submitted = Launch(Save);
		if (!Submitted) return RejectSingle(std::move(Submitted.error()));
		return std::move(Submitted->Completion);
	}

	struct FPackageSaveQueue::FImpl
	{
		static constexpr size_t Window = 8;
		struct FPending { size_t Index; FAccepted Save; };
		std::vector<FPending> Running;
		std::shared_ptr<FSaveContext> Deferred;
		size_t DeferredIndex = 0;
	};

	FPackageSaveQueue::FPackageSaveQueue() : Impl(std::make_unique<FImpl>())
	{
		Impl->Running.reserve(FImpl::Window);
	}
	FPackageSaveQueue::~FPackageSaveQueue() = default;
	auto FPackageSaveQueue::NumRunning() const -> size_t { return Impl->Running.size(); }
	auto FPackageSaveQueue::CanSubmit() const -> bool { return NumRunning() < FImpl::Window; }
	auto FPackageSaveQueue::HasDeferred() const -> bool { return Impl->Deferred != nullptr; }
	auto FPackageSaveQueue::DiscardDeferred() -> void { Impl->Deferred.reset(); }

	auto FPackageSaveQueue::TakeCompleted(bool bWait) -> std::optional<FCompleted>
	{
		check(IsInGameThread());
		auto& Running = Impl->Running;
		if (Running.empty()) return {};
		auto Done = std::ranges::find_if(Running, [](const auto& Item) { return Item.Save.Completion.IsCompleted(); });
		if (Done == Running.end())
		{
			if (!bWait) return {};
			// Only disk tasks can progress without GameThread. Retract the
			// matching continuation without pumping unrelated callbacks.
			std::array<Tasks::FTask, FImpl::Window> Events;
			for (size_t I = 0; I < Running.size(); ++I) Events[I] = Running[I].Save.Disk;
			Done = Running.begin() + Tasks::WaitAny(std::span{Events}.first(Running.size()));
			Done->Save.Completion.Wait(std::numeric_limits<double>::infinity());
		}
		FCompleted Completed{Done->Index, Done->Save.Completion.GetResult()};
		Running.erase(Done);
		DPackage::PollAsyncSaves();
		return Completed;
	}

	auto FPackageSaveQueue::Submit(size_t Index, DPackage* Package, const FPrepare& Prepare,
		const std::function<bool()>& CanContinue, bool bWait) -> FSubmission
	{
		check(IsInGameThread() && CanSubmit());
		check(!Impl->Deferred || Impl->DeferredIndex == Index);
		const bool Async = !bWait || (IsTaskSchedulerRunning() && IsGameThreadAcceptingTasks());
		auto Handle = [&](FAdmissionFailure Failure) -> FSubmission {
			if (auto* Error = std::get_if<FSavePackageResult>(&Failure))
			{
				DiscardDeferred();
				return std::move(*Error);
			}
			if (Impl->Deferred) Impl->Deferred->ProtectCapturedEdits();
			if (bWait) std::get<FDeferred>(Failure).Blocker.Wait(std::numeric_limits<double>::infinity());
			return ESubmission::Deferred;
		};
		if (!Impl->Deferred)
		{
			if (Async)
				if (auto Failure = CheckAdmission(Package)) return Handle(std::move(*Failure));
			FPackageSaveOptions Options;
			if (auto Ready = Prepare(Options); !Ready) return Ready;
			auto Save = std::make_shared<FSaveContext>();
			if (auto Ready = Save->Prepare(Package, Options); !Ready) return Ready;
			Impl->Deferred = std::move(Save);
			Impl->DeferredIndex = Index;
		}
		if (CanContinue && !CanContinue())
		{
			DiscardDeferred();
			return ESubmission::Cancelled;
		}
		if (!Async)
		{
			auto Save = std::move(Impl->Deferred);
			Save->InnerSave();
			return Save->EndSave();
		}
		auto Submitted = Launch(Impl->Deferred);
		if (!Submitted) return Handle(std::move(Submitted.error()));
		Impl->Running.push_back({Index, std::move(*Submitted)});
		Impl->Deferred.reset();
		return ESubmission::Accepted;
	}
}
