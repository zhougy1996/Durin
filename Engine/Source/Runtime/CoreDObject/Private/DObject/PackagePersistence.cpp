#include "DObject/PackagePersistence.h"
#include "Logging/LogMacros.h"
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
		std::unordered_set<const DPackage*> ActivePackages;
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
	namespace
	{
		struct FSaveGuard
		{
			const DPackage* Package;
			~FSaveGuard() { ActivePackages.erase(Package); }
		};

		class FSaveContext final
		{
		public:
			auto Prepare(DPackage* InPackage, const FPackageSaveOptions& Options) -> FSavePackageResult;
			auto StageFiles() -> void;
			auto EndSave() -> FSavePackageResult;
			auto OnSubmitted(Tasks::FTask Disk, Tasks::FTask Completion) -> void;

			TStrongObjectPtr<DPackage> Package;
			uint64 DetachedBytes = 0;

		private:
			struct FTargets
			{
				FFilePath Bulk, Alternate;
				FFilePublicationStamp MainStamp, BulkStamp, AlternateStamp;
				std::shared_ptr<FPackageFileAccess> Access;
			};
			auto BeginSave(const FPackageSaveOptions& Options, FTargets& Targets) -> FSavePackageResult;
			auto Encode(ObjectPackage::FLinkerTables& Linker, const FTargets& Targets) -> FSavePackageResult;
			auto Commit() -> FSavePackageResult;
			std::shared_ptr<IPackageSavePolicy> Policy;
			std::vector<TStrongObjectPtr<DObject>> Exports;
			FPackageExportSnapshot DiskExports;
			FXxHash128 MainDigest{};
			FPackagePath Identity;
			std::filesystem::path Destination;
			std::optional<ObjectPackage::FPackageMetadata> Metadata;
			std::optional<FPackageFileTransaction> Write;
			FSavePackageResult StageResult;
			bool bRetiringPrevious = false;
			bool bAuthoredSave = false;
			bool bKeepDirty = false;
		};
	}

	auto FSaveContext::StageFiles() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Stage");
		try { StageResult = Write->Stage(); }
		catch (const std::exception& Error) { StageResult = Fail(PackageWriteErrors::IoError, Error.what()); }
	}

	auto FSaveContext::Commit() -> FSavePackageResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Commit");
		if (!StageResult) return std::move(StageResult);
		if (Policy)
			if (auto Ready = Policy->ValidateDestination(*Metadata, Destination); !Ready) return Ready;
		if (!Package.IsValid() || Package->IsGarbage() || Package->IsGraphPrivate() || Package->GetPackagePathIdentity() != Identity)
			return Fail(PackageSaveErrors::StaleData, "Package changed while saving.");
		if (!bRetiringPrevious && PackageFiles::CheckAlternate(Destination))
			return Fail(PackageSaveErrors::StaleData, "Alternate package path changed while saving.");
		auto Result = Write->Commit();
		if (!Result) return Result;

		// No file access is held from this point. Only catalog publication can fail the saved result.
		if (bAuthoredSave)
		{
			const auto CapturedRevision = DiskExports.ModificationRevision;
			Package->RecordDiskExports(std::move(DiskExports), MainDigest, Package->GetPackageFlags());
			if (!bKeepDirty)
			{
				if (Package->GetModificationRevision() == CapturedRevision) Package->ClearDirty();
				// Undo can restore the old disk state while a newer snapshot is in flight.
				else if (!Package->IsDirty())
				{
					try { Package->MarkDirty(); }
					catch (const std::exception& Error)
					{
						DURIN_WARN("Package {} saved, but a dirty listener failed: {}", Identity.ToString(), Error.what());
					}
				}
			}
		}
		if (Policy)
		{
			try { Result.Error = Policy->Publish(Package.Get(), Destination, std::move(*Metadata)); }
			catch (const std::exception& Error)
			{
				Result.Error.emplace(PackageSaveErrors::PublicationFailed, Error.what());
			}
		}
		if (bAuthoredSave)
		{
			try { OnPackageSaved().Broadcast(*Package); }
			catch (const std::exception& Error)
			{
				DURIN_WARN("Package {} saved, but a listener failed: {}", Identity.ToString(), Error.what());
			}
		}
		return Result;
	}

	auto FSaveContext::EndSave() -> FSavePackageResult
	{
		check(IsInGameThread());
		if (!ActivePackages.insert(Package.Get()).second)
			return Fail(PackageSaveErrors::Busy, "Package save is already running.");
		FSaveGuard Guard{Package.Get()};
		try { return Commit(); }
		catch (const std::exception& Error)
		{
			auto Result = Fail(PackageWriteErrors::IoError, Error.what());
			Result.State = EPackageWriteState::Unknown;
			return Result;
		}
	}

	static auto Launch(const std::shared_ptr<FSaveContext>& Save) -> std::expected<FAccepted, FAdmissionFailure>
	{
		if (auto Failure = CheckAdmission(Save->Package.Get(), Save->DetachedBytes))
			return std::unexpected(std::move(*Failure));
		{ std::lock_guard Lock(AsyncSaveMutex); AsyncSaves.reserve(AsyncSaves.size() + 1); }
		Tasks::FTaskEvent Disk("Package.WriteComplete");
		if (!GetAsyncFileIOThreadPool().Enqueue("Package.Write", [Disk, Operation = Save]() mutable noexcept {
			bExecutingSaveWrite = true;
			Operation->StageFiles();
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
	}

	auto FSaveContext::Prepare(DPackage* InPackage, const FPackageSaveOptions& Options) -> FSavePackageResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Prepare");
		check(IsInGameThread());
		if (!InPackage || !InPackage->IsAssetPackage() || InPackage->IsGraphPrivate())
			return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPackageType, "A live persistent package is required."}};
		if (!ActivePackages.insert(InPackage).second)
			return {.Error = UnifiedError::FError{PackageSaveErrors::Busy, "Package save is already running."}};
		FSaveGuard Guard{InPackage};
		Package.Reset(InPackage);
		FTargets Targets;
		if (auto Ready = BeginSave(Options, Targets); !Ready) return Ready;
		ObjectPackage::FLinkerTables Linker;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Capture");
			if (auto Capture = CapturePackage(InPackage, Linker, Options.Mode, Options.Capture, bAuthoredSave ? &DiskExports : nullptr); !Capture)
				return {.Error = ToError(Capture.error())};
		}
		// PreSave can add new top-level exports. Retain the final roots during staging.
		if (Exports.size() != Package->GetTopLevelAssets().size())
		{
			Exports.clear();
			for (auto* Asset : Package->GetTopLevelAssets()) Exports.emplace_back(Asset);
		}
		return Encode(Linker, Targets);
	}

	auto FSaveContext::BeginSave(const FPackageSaveOptions& Options, FTargets& Targets) -> FSavePackageResult
	{
		for (DObject* Asset : Package->GetTopLevelAssets()) Exports.emplace_back(Asset);
		Policy = Options.Policy;
		bKeepDirty = Options.bKeepDirty;
		Identity = Package->GetPackagePathIdentity();
		bAuthoredSave = !Options.Capture.bCooking && !Options.Capture.ObjectFilter
			&& !Options.Capture.PropertyFilter
			&& (!Options.Capture.SaveOverrides || Options.Capture.SaveOverrides->IsEmpty());
		Destination = Options.Destination;
		if (Destination.empty() || !PackageFiles::IsPackage(Destination))
			return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPath, "An explicit package destination is required."}};
		std::error_code Ec;
		Destination = std::filesystem::absolute(Destination, Ec).lexically_normal();
		if (Ec) return {.Error = UnifiedError::FError{PackageSaveErrors::InvalidPath, Ec.message()}};
		Targets.Bulk = PackageFiles::Bulk(Destination);
		Targets.Alternate = PackageFiles::Alternate(Destination);
		const std::array Paths{Destination, Targets.Bulk, Targets.Alternate};
		Targets.Access = FPackageFileAccess::TryAcquire(Paths, false);
		if (!Targets.Access) return Fail(PackageSaveErrors::Busy, "Package output is being written.");
		std::optional<FFileSystemError> InspectionError;
		if (!FFilePublicationStamp::Inspect(Destination, Targets.MainStamp, &InspectionError)
			|| !FFilePublicationStamp::Inspect(Targets.Bulk, Targets.BulkStamp, &InspectionError)
			|| !FFilePublicationStamp::Inspect(Targets.Alternate, Targets.AlternateStamp, &InspectionError))
			return {.Error = ToError(*InspectionError)};
		if (Targets.AlternateStamp.Exists)
		{
			if (Targets.MainStamp.Exists)
				return Fail(PackageSaveErrors::InvalidPath, "Conflicting or stale package paths: "
					+ Destination.generic_string() + " and " + Targets.Alternate.generic_string());
			const auto Digest = FFileHelper::HashFileXx128(Targets.Alternate);
			if (!Digest || *Digest != Package->GetDiskImageDigest())
				return Fail(PackageSaveErrors::StaleData, "Cannot retire an unowned or changed package file.");
			bRetiringPrevious = true;
		}
		return {};
	}

	auto FSaveContext::Encode(ObjectPackage::FLinkerTables& Linker, const FTargets& Targets) -> FSavePackageResult
	{
		FByteBuffer Bytes, Bulk;
		if (PackageFiles::ParseExtension(Destination.extension().generic_string()) != PackageExtension(Linker.Metadata.Summary.PackageFlags))
			return Fail(PackageSaveErrors::InvalidPackageType, "Package extension does not match captured package flags.");
		// The writer rebuilds the canonical name table from the captured values.
		Linker.Names.clear();
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.Save.Encode");
		if (Policy) Metadata.emplace();
		if (auto Encoded = ObjectPackage::WritePackage(Linker, Bytes, Bulk, Metadata ? &*Metadata : nullptr); !Encoded)
			return {.Error = ObjectPackage::ToError(Encoded)};
		if (Policy)
			if (auto Ready = Policy->ValidateMetadata(*Metadata); !Ready) return Ready;
		if (Package->GetPackagePathIdentity() != Identity)
			return {.Error = UnifiedError::FError{PackageSaveErrors::StaleData, "Package changed during capture."}};
		MainDigest = FXxHash128::HashBuffer(Bytes);
		DetachedBytes = Bytes.size() + Bulk.size();
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("bytes={}", DetachedBytes));
		std::vector<FPackageWriteFile> Files;
		if (bRetiringPrevious) Files.push_back({Targets.Alternate, Targets.AlternateStamp, std::nullopt});
		if (Bulk.empty()) Files.push_back({Targets.Bulk, Targets.BulkStamp, std::nullopt});
		else Files.push_back({Targets.Bulk, Targets.BulkStamp, std::move(Bulk)});
		Files.push_back({Destination, Targets.MainStamp, std::move(Bytes)});
		Write.emplace(std::move(Files));
		return {};
	}

	auto DPackage::Save(const FPackageSaveOptions& Options) -> FSavePackageResult
	{
		FSaveContext Save;
		if (auto Ready = Save.Prepare(this, FPackageSaveOptions(Options)); !Ready) return Ready;
		Save.StageFiles();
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
		struct FRequest { size_t Index; DPackage* Package; };
		struct FRunning { FRequest Request; FAccepted Save; };
		std::vector<TStrongObjectPtr<DObject>> Owners;
		std::deque<FRequest> Pending;
		std::vector<FRunning> Running;
		// Only the front request may have already captured its revision.
		std::shared_ptr<FSaveContext> Captured;

		auto Complete(FRequest Request, FSavePackageResult Result, const FCallbacks& Callbacks) -> void
		{
			const bool Retryable = !Result && Result.State == EPackageWriteState::NotCommitted;
			if (Callbacks.Complete(Request.Index, std::move(Result)) && Retryable)
				Pending.insert(Pending.begin() + (Captured ? 1 : 0), Request);
		}

		auto Collect(const FCallbacks& Callbacks, bool bWait) -> bool
		{
			if (Running.empty()) return false;
			auto Done = std::ranges::find_if(Running, [](const auto& Item) { return Item.Save.Completion.IsCompleted(); });
			if (Done == Running.end())
			{
				if (!bWait) return false;
				// Only disk tasks can progress without GameThread. Retract the
				// matching continuation without pumping unrelated callbacks.
				std::array<Tasks::FTask, Window> Events;
				for (size_t I = 0; I < Running.size(); ++I) Events[I] = Running[I].Save.Disk;
				Done = Running.begin() + Tasks::WaitAny(std::span{Events}.first(Running.size()));
				Done->Save.Completion.Wait(std::numeric_limits<double>::infinity());
			}
			auto Request = Done->Request;
			auto Result = Done->Save.Completion.GetResult();
			Running.erase(Done);
			DPackage::PollAsyncSaves();
			Complete(Request, std::move(Result), Callbacks);
			return true;
		}
	};

	FPackageSaveQueue::FPackageSaveQueue() : Impl(std::make_unique<FImpl>())
	{
		Impl->Running.reserve(FImpl::Window);
	}
	FPackageSaveQueue::~FPackageSaveQueue() = default;

	auto FPackageSaveQueue::Enqueue(size_t Index, DPackage& Package) -> void
	{
		check(IsInGameThread());
		Impl->Owners.emplace_back(&Package);
		for (auto* Asset : Package.GetTopLevelAssets()) Impl->Owners.emplace_back(Asset);
		Impl->Pending.push_back({Index, &Package});
	}

	auto FPackageSaveQueue::NumOutstanding() const -> size_t
	{
		return Impl->Pending.size() + Impl->Running.size();
	}

	auto FPackageSaveQueue::CancelPending() -> std::vector<size_t>
	{
		check(IsInGameThread());
		std::vector<size_t> Cancelled;
		Cancelled.reserve(Impl->Pending.size());
		for (const auto& Request : Impl->Pending) Cancelled.push_back(Request.Index);
		Impl->Pending.clear();
		Impl->Captured.reset();
		return Cancelled;
	}

	auto FPackageSaveQueue::Advance(const FCallbacks& Callbacks, bool bWait) -> bool
	{
		check(IsInGameThread());
		const bool CanStart = !Impl->Pending.empty() && Impl->Running.size() < FImpl::Window;
		if (Impl->Collect(Callbacks, bWait && !CanStart)) return true;
		if (!CanStart) return false;

		const auto Request = Impl->Pending.front();
		auto Finish = [&](FSavePackageResult Result) {
			Impl->Captured.reset();
			Impl->Pending.pop_front();
			Impl->Complete(Request, std::move(Result), Callbacks);
			return true;
		};
		auto Handle = [&](FAdmissionFailure Failure) {
			if (auto* Error = std::get_if<FSavePackageResult>(&Failure)) return Finish(std::move(*Error));
			if (!bWait) return false;
			std::get<FDeferred>(Failure).Blocker.Wait(std::numeric_limits<double>::infinity());
			return true;
		};
		const bool Async = !bWait || (IsTaskSchedulerRunning() && IsGameThreadAcceptingTasks());
		if (!Impl->Captured)
		{
			if (Async)
				if (auto Failure = CheckAdmission(Request.Package)) return Handle(std::move(*Failure));
			FPackageSaveOptions Options;
			if (auto Ready = Callbacks.Prepare(Request.Index, Request.Package, Options); !Ready) return Finish(std::move(Ready));
			Impl->Captured = std::make_shared<FSaveContext>();
			if (auto Ready = Impl->Captured->Prepare(Request.Package, Options); !Ready) return Finish(std::move(Ready));
		}
		if (Callbacks.CanContinue && !Callbacks.CanContinue()) return false;
		if (!Async)
		{
			Impl->Captured->StageFiles();
			return Finish(Impl->Captured->EndSave());
		}
		auto Submitted = Launch(Impl->Captured);
		if (!Submitted) return Handle(std::move(Submitted.error()));
		Impl->Running.push_back({Request, std::move(*Submitted)});
		Impl->Captured.reset();
		Impl->Pending.pop_front();
		return true;
	}
}
