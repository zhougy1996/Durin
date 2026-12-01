#include "AssetImportTask.h"
#include "Factories/Factory.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/FeedbackContext.h"
#include "Import/AssetImportTaskAccess.h"
#include "Threading/RunnableThread.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	namespace
	{
		thread_local bool GBlockingImportWait = false;
	}

	IAsyncAssetImportResult::IAsyncAssetImportResult() : Status(std::make_shared<FImportResult>()) {}

	auto FImportResult::WaitUntilDone() const -> void
	{
		check(IsInGameThread());
		if (IsDone()) return;
		check(WaitForCompletion);
		// Completing the run releases the binding and may release the caller's handle.
		const auto Owner = shared_from_this();
		const auto Wait = WaitForCompletion;
		Wait(*Owner);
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
		WaitForCompletion = {};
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

	auto IAsyncAssetImportResult::IsInBlockingWait() -> bool { return GBlockingImportWait; }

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

	auto FAssetImportTaskAccess::Begin(DAssetImportTask& Task) -> bool
	{
		check(IsInGameThread());
		if (Task.bRunning || Task.bAdvancing) return false;
		Task.bHasCompleted = false;
		Task.ImportResult.reset();
		Task.TaskRetirement.reset();
		Task.Results.clear(); Task.ObjectView.clear(); Task.ImportedObjectPaths.clear();
		Task.bRunning = true;
		return true;
	}
	auto FAssetImportTaskAccess::Attach(DAssetImportTask& Task, std::shared_ptr<IAsyncAssetImportResult> AsyncResult,
		std::function<void(const FImportResult&)> WaitForCompletion, std::function<void()> Completion) -> void
	{
		check(Task.bRunning && !Task.AsyncResult);
		Task.ImportResult = AsyncResult->GetImportResult();
		Task.AsyncResult = std::move(AsyncResult);
		Task.ImportResult->WaitForCompletion = std::move(WaitForCompletion);
		Task.Completion = std::move(Completion);
	}
	auto FAssetImportTaskAccess::CompleteSynchronous(DAssetImportTask& Task, const TStrongObjectPtr<DObject>& Object) -> void
	{
		check(IsInGameThread());
		if (Task.bRunning && !Task.AsyncResult) Complete(Task, std::span{&Object, 1});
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
		Task.AsyncResult.reset();
		const auto Completion = std::exchange(Task.Completion, {});
		if (Completion) Completion();
		Task.bHasCompleted = true;
		TGuardValue Notifying(Task.bAdvancing, true);
		if (const auto Results = Task.ImportResult)
		{
			if (!Results->ImportedObjects.empty()) Task.TrackResultOwnership();
			Results->Finish();
		}
		Task.OnDone(std::exchange(Task.DoneCallback, {}));
	}
	auto FAssetImportTaskAccess::Tick(DAssetImportTask& Task, bool bBlockingWait) -> void
	{
		check(IsInGameThread());
		checkf(!bBlockingWait || !Task.bAdvancing, "Cannot wait for an import from its own execution callback.");
		if (!Task.bRunning || !Task.AsyncResult || Task.bAdvancing) return;
		TGuardValue Advancing(Task.bAdvancing, true);
		TGuardValue BlockingWait(GBlockingImportWait, bBlockingWait);
		const auto AsyncResult = Task.AsyncResult;
		const auto Run = Task.ImportResult;
		bool bDelivered = false;
		AsyncResult->Advance([&](FAssetImportReport Report, std::vector<TStrongObjectPtr<DObject>> Objects) {
			checkf(!bDelivered, "An adapter can complete an import only once.");
			Run->Result = std::move(Report);
			Run->ImportedObjects = std::move(Objects);
			bDelivered = true;
		});
		Run->Progress.bCancellationRequested = Run->IsCanceled();
		if (bDelivered) Complete(Task, Run->ImportedObjects);
	}
	auto FAssetImportTaskAccess::CancelAndDrain(DAssetImportTask& Task) -> void
	{
		checkf(!Task.bAdvancing, "Cannot retire an import provider from its own execution callback.");
		if (Task.AsyncResult) Task.AsyncResult->Cancel();
		(void)Task.GetObjects();
	}
	auto DAssetImportTask::OnDone(std::function<void(const DAssetImportTask&)> Callback) -> void
	{
		check(IsInGameThread());
		if (!bHasCompleted)
		{
			DoneCallback = std::move(Callback);
			return;
		}
		if (!Callback) return;
		// Keep the completed run readable throughout notification.
		TStrongObjectPtr<DAssetImportTask> Owner(this);
		TGuardValue Notifying(bAdvancing, true);
		try { Callback(*this); }
		catch (const std::exception& Error) { FFeedbackContext::Get().Error(Error.what()); }
		catch (...) { FFeedbackContext::Get().Error("Asset import completion callback threw an exception."); }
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
