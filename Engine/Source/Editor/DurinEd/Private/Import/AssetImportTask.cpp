#include "AssetImportTask.h"
#include "Asset/AssetCompilingManager.h"
#include "Tasks/TaskScheduler.h"
#include "Factories/Factory.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/FeedbackContext.h"
#include "Import/AssetImportTaskAccess.h"
#include "Threading/RunnableThread.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	auto FImportResult::WaitUntilDone() const -> void
	{
		check(IsInGameThread());
		if (IsDone()) return;
		check(Driver);
		// Completion removes the active entry and observers can release the caller's handle.
		const auto Run = shared_from_this();
		const auto& Active = Driver->ActiveImports.at(Submission);
		while (!Run->IsDone())
		{
			FAssetImportTaskAccess::Advance(Active, true);
			if (!Run->IsDone()) std::this_thread::yield();
		}
	}

	auto FImportResult::OnDone(std::function<void(const FImportResult&)> Callback) -> void
	{
		check(IsInGameThread());
		if (!IsDone())
		{
			DoneCallback = std::move(Callback);
			return;
		}
		if (!Callback) return;
		// A late observer can release the last external handle inside its callback.
		const auto Owner = shared_from_this();
		try { Callback(*Owner); }
		catch (const std::exception& Error) { FFeedbackContext::Get().Error(Error.what()); }
		catch (...) { FFeedbackContext::Get().Error("Asset import result callback threw an exception."); }
	}

	auto FImportResult::Finish() -> void
	{
		check(!IsDone());
		Driver->ActiveImports.erase(Submission);
		Driver = nullptr;
		Progress.Phase = EAssetImportPhase::Completed;
		Progress.Activity = Result.Message.empty() ? "Import complete" : Result.Message;
		OnDone(std::exchange(DoneCallback, {}));
	}

	auto FImportResult::GetImportedObjects() const -> const std::vector<DObject*>&
	{
		check(IsInGameThread());
		ObjectView.clear();
		if (!IsDone()) return ObjectView;
		for (const auto& Owner : ImportedObjects)
			if (auto* Object = Owner.Get(); IsValid(Object)) ObjectView.push_back(Object);
		return ObjectView;
	}

	DAssetImportTask::DAssetImportTask(const FObjectInitializer& Initializer) : Super(Initializer) {}

	auto DAssetImportTask::TrackResultOwnership() -> void
	{
		// A retired task must release its native pins immediately, even before GC.
		// External observers keep their own share of the same completed run.
		static std::weak_ptr<FObjectReferencePurgeRegistration> SharedRetirement;
		TaskRetirement = SharedRetirement.lock();
		if (!TaskRetirement)
		{
			TaskRetirement = std::make_shared<FObjectReferencePurgeRegistration>([](DObject& Object) {
				if (auto* Retired = Cast<DAssetImportTask>(&Object); Retired && Retired->TaskRetirement && Object.IsGarbage())
				{
					Retired->ImportResult.reset();
					Retired->TaskRetirement.reset();
				}
			});
			SharedRetirement = TaskRetirement;
		}
	}

	auto FAssetImportTaskAccess::Begin(DAssetImportTask& Task, bool ForceAsync) -> const FAssetImportInputs*
	{
		check(IsInGameThread());
		if (Task.bRunning || Task.bAdvancing) return nullptr;
		Task.ImportResult.reset();
		Task.TaskRetirement.reset();
		Task.Results.clear(); Task.ObjectView.clear(); Task.ImportedObjectPaths.clear();
		Task.ActiveInputs = Task.Inputs;
		if (ForceAsync) Task.ActiveInputs.bAsync = true;
		Task.bRunning = true;
		return &Task.ActiveInputs;
	}
	auto IAssetImportOperation::ClaimDestinations(std::unordered_set<FPackagePath> Paths) -> std::optional<FPackagePath>
	{
		for (const auto& [Id, Active] : Driver->ActiveImports)
		{
			const auto& Other = Active.Operation->Destinations;
			if (Other.empty()) continue;
			for (const auto& Path : Paths)
				if (Other.contains(Path)) return Path;
		}
		Destinations = std::move(Paths);
		return {};
	}

	auto FAssetImportTaskAccess::Attach(const TStrongObjectPtr<DAssetImportTask>& Owner,
		std::unique_ptr<IAssetImportOperation> Operation, uint64 Adapter) -> std::shared_ptr<FImportResult>
	{
		auto& Task = *Owner;
		check(Task.bRunning && !Task.ImportResult);
		const auto Run = std::make_shared<FImportResult>();
		Task.ImportResult = Run;
		Run->Driver = this;
		Operation->Driver = this;
		Run->Submission = ++NextSubmission;
		const auto Active = ActiveImports.emplace(Run->Submission, FActiveImport{Adapter, Owner, std::move(Operation)}).first;
		const bool Wait = !Task.ActiveInputs.bAsync;
		Advance(Active->second, false);
		if (Wait) Run->WaitUntilDone();
		return Run;
	}
	auto FAssetImportTaskAccess::CompleteSynchronous(DAssetImportTask& Task, const TStrongObjectPtr<DObject>& Object) -> void
	{
		check(IsInGameThread());
		if (Task.bRunning && !Task.ImportResult) Complete(Task, std::span{&Object, 1});
	}
	auto FAssetImportTaskAccess::Complete(DAssetImportTask& Task, std::span<const TStrongObjectPtr<DObject>> Objects) -> void
	{
		check(IsInGameThread()); check(Task.bRunning);
		for (const auto& Owner : Objects) if (auto* Object = Owner.Get(); IsValid(Object))
		{
			if (!Task.ImportResult) Task.Results.emplace_back(Object);
			Task.ImportedObjectPaths.push_back(Object->GetObjectPath());
		}
		Task.bRunning = false;
		Task.ActiveInputs = {};
		TGuardValue Notifying(Task.bAdvancing, true);
		if (const auto Results = Task.ImportResult)
		{
			if (!IsValid(&Task)) Task.ImportResult.reset();
			else if (!Results->ImportedObjects.empty()) Task.TrackResultOwnership();
			Results->Finish();
		}
	}
	auto FAssetImportTaskAccess::Advance(const FActiveImport& Active, bool bBlockingWait) -> void
	{
		check(IsInGameThread());
		// Completion erases Active before notifying observers. Keep the task pinned through the guard.
		const auto Task = Active.Task;
		checkf(!bBlockingWait || !Task->bAdvancing, "Cannot wait for an import from its own execution callback.");
		if (Task->bAdvancing) return;
		TGuardValue Advancing(Task->bAdvancing, true);
		// The editor loop already delivers these completions once per frame.
		if (bBlockingWait)
		{
			ProcessThreadUntilIdle();
			FAssetCompilingManager::Get().ProcessAsyncTasks(true);
		}
		auto& Run = *Task->ImportResult;
		if (!IsValid(Task.Get())) Run.Cancel();
		auto Completion = Active.Operation->Advance(Run.Progress, Run.bCanceled);
		if (!Completion) return;
		Run.Result = std::move(Completion->Report);
		Run.ImportedObjects = std::move(Completion->Objects);
		Complete(*Task, Run.ImportedObjects);
	}
	auto FAssetImportTaskAccess::ForEachActiveImport(auto Visit) -> void
	{
		// Completion can erase this entry and peers, then resubmit the same tasks.
		const auto Last = NextSubmission;
		auto It = ActiveImports.begin();
		while (It != ActiveImports.end() && It->first <= Last)
		{
			const auto Id = It->first;
			Visit(It->second);
			It = ActiveImports.upper_bound(Id);
		}
	}

	auto FAssetImportTaskAccess::Tick() -> void
	{
		ForEachActiveImport([](const FActiveImport& Active) { Advance(Active, false); });
	}

	auto FAssetImportTaskAccess::CancelAndDrain(uint64 Adapter) -> void
	{
		ForEachActiveImport([Adapter](const FActiveImport& Active) {
			if (Adapter && Active.Adapter != Adapter) return;
			checkf(!Active.Task->bAdvancing, "Cannot retire an import provider from its own execution callback.");
			const auto Run = Active.Task->ImportResult;
			Run->Cancel();
			Run->WaitUntilDone();
		});
		// Module shutdown also waits for follow-up work accepted during cancellation.
		if (!Adapter)
			while (!ActiveImports.empty()) ActiveImports.rbegin()->second.Task->ImportResult->WaitUntilDone();
	}

	auto DAssetImportTask::GetObjects() const -> const std::vector<DObject*>&
	{
		check(IsInGameThread());
		checkf(!bRunning || ImportResult, "Cannot wait for an import task from its synchronous callback.");
		if (const auto Run = ImportResult)
		{
			Run->WaitUntilDone();
			return Run->GetImportedObjects();
		}
		ObjectView.clear();
		for (const auto& Object : Results) if (Object.IsValid()) ObjectView.push_back(Object.Get());
		return ObjectView;
	}
	auto DAssetImportTask::IsAsyncImportComplete() const -> bool
	{ check(IsInGameThread()); return !bRunning; }
}
