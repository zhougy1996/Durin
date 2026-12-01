#include "AssetImportTask.h"
#include "Factories/Factory.h"
#include "Import/AssetImportTaskAccess.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	DAssetImportTask::DAssetImportTask(const FObjectInitializer& Initializer) : Super(Initializer) {}

	auto FAssetImportTaskAccess::Begin(DAssetImportTask& Task) -> bool
	{
		check(IsInGameThread());
		if (Task.bRunning) return false;
		Task.Results.clear(); Task.ObjectView.clear(); Task.ImportedObjectPaths.clear();
		Task.bRunning = true;
		return true;
	}
	auto FAssetImportTaskAccess::Attach(DAssetImportTask& Task, std::shared_ptr<IAsyncAssetImportResult> AsyncResult, std::function<void()> Completion) -> void
	{ check(Task.bRunning && !Task.AsyncResult); Task.AsyncResult = std::move(AsyncResult); Task.Completion = std::move(Completion); }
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
			Task.Results.emplace_back(Object);
			Task.ImportedObjectPaths.push_back(Object->GetObjectPath());
		}
		Task.bRunning = false;
		Task.AsyncResult.reset();
		const auto Completion = std::exchange(Task.Completion, {});
		if (Completion) Completion();
	}
	auto FAssetImportTaskAccess::Tick(DAssetImportTask& Task) -> void
	{
		check(IsInGameThread());
		if (!Task.bRunning || !Task.AsyncResult || Task.bAdvancing) return;
		Task.bAdvancing = true;
		struct FGuard { bool& Flag; ~FGuard() { Flag = false; } } Guard{Task.bAdvancing};
		const auto AsyncResult = Task.AsyncResult;
		if (AsyncResult->Advance()) Complete(Task, AsyncResult->TakeImportedObjects());
	}
	auto FAssetImportTaskAccess::CancelAndDrain(DAssetImportTask& Task) -> void
	{
		checkf(!Task.bAdvancing, "Cannot retire an import provider from its own execution callback.");
		if (Task.AsyncResult) Task.AsyncResult->Cancel();
		(void)Task.GetObjects();
	}
	auto DAssetImportTask::GetObjects() const -> const std::vector<DObject*>&
	{
		check(IsInGameThread());
		checkf(!bAdvancing && (!bRunning || AsyncResult), "Cannot wait for an import task from its synchronous callback.");
		auto& Mutable = const_cast<DAssetImportTask&>(*this);
		while (bRunning)
		{
			FAssetImportTaskAccess::Tick(Mutable);
			if (bRunning) std::this_thread::yield();
		}
		ObjectView.clear();
		for (const auto& Object : Results) if (Object.IsValid()) ObjectView.push_back(Object.Get());
		return ObjectView;
	}
	auto DAssetImportTask::IsAsyncImportComplete() const -> bool
	{ check(IsInGameThread()); return !bRunning; }
}
