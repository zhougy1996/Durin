#include "AssetTools/AssetImportManager.h"
#include "CoreGlobals.h"
#include "DObject/AssetPath.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Factories/Factory.h"
#include "FileHelpers.h"
#include "Import/AssetImportTaskAccess.h"
#include "Misc/FeedbackContext.h"
#include "Misc/StringConvert.h"
#include "Threading/RunnableThread.h"

namespace Durin::AssetToolsPrivate
{
	auto FAssetImportManager::Register(FAccepts Accepts, FCreate Create) -> uint64
	{
		check(IsInGameThread());
		const auto Id = ++NextAdapterId;
		Adapters.push_back(std::make_shared<FAdapter>(FAdapter{Id, std::move(Accepts), std::move(Create)}));
		return Id;
	}

	auto FAssetImportManager::Unregister(uint64 Id) -> void
	{
		check(IsInGameThread());
		for (const auto& Adapter : Adapters) if (Adapter->Id == Id)
			requiref(Adapter->Dispatches == 0, "Cannot retire an import adapter from its dispatch callback.");
		std::erase_if(Adapters, [&](const auto& Adapter) { return Adapter->Id == Id; });
		const auto Snapshot = ActiveImports;
		for (const auto& Active : Snapshot)
		{
			if (Active.Adapter != Id) continue;
			if (auto* Task = Active.Task.Get())
			{
				if (Task->GetImportResult() == Active.Run) FAssetImportTaskAccess::CancelAndDrain(*Task);
			}
			else
			{
				std::erase_if(ActiveImports, [&](const auto& Entry) {
					return Entry.Adapter == Id && Entry.Task.GetKey() == Active.Task.GetKey();
				});
			}
		}
	}

	auto FAssetImportManager::SetBrowserSync(std::function<void(std::span<DObject* const>)> Callback) -> void
	{
		check(IsInGameThread());
		BrowserSync = std::move(Callback);
	}

	auto FAssetImportManager::Shutdown() -> void
	{
		const auto Snapshot = ActiveImports;
		for (const auto& Active : Snapshot)
			if (auto* Task = Active.Task.Get(); Task && Task->GetImportResult() == Active.Run)
				FAssetImportTaskAccess::CancelAndDrain(*Task);

		// Standalone module shutdown can still accept follow-up work from a completion callback.
		while (!ActiveImports.empty())
		{
			const auto Active = ActiveImports.back();
			if (Active.Task.IsValid()) Active.Run->WaitUntilDone();
			else ActiveImports.pop_back();
		}
		BrowserSync = {};
	}

	auto FAssetImportManager::WaitForCompletion(DAssetImportTask& Task, const FImportResult& Run) -> void
	{
		check(IsInGameThread());
		const TStrongObjectPtr<DAssetImportTask> Owner(&Task);
		while (!Run.IsDone())
		{
			FAssetImportTaskAccess::Tick(Task, true);
			if (!Run.IsDone()) std::this_thread::yield();
		}
	}

	auto FAssetImportManager::Tick() -> void
	{
		const auto Snapshot = ActiveImports;
		for (const auto& Active : Snapshot)
		{
			if (auto* Task = Active.Task.Get())
			{
				if (Task->GetImportResult() == Active.Run) FAssetImportTaskAccess::Tick(*Task);
			}
			else
			{
				// A task marked as garbage cannot advance to its retirement callback.
				std::erase_if(ActiveImports, [&](const auto& Entry) { return Entry.Task.GetKey() == Active.Task.GetKey(); });
			}
		}
	}
	auto FAssetImportManager::ImportAssets(std::span<const std::string> Files, std::string_view Destination, DFactory* Factory,
		bool Sync, std::vector<std::pair<std::string, std::string>>* Mappings, bool Async, bool Scene, const FImportWithFactory& ImportWithFactory) -> std::vector<DObject*>
	{
		check(IsInGameThread());
		if (IsEngineExitRequested()) return {};
		const std::vector<std::string> Filenames(Files.begin(), Files.end());
		const auto Destinations = Mappings ? *Mappings : std::vector<std::pair<std::string, std::string>>{};
		TStrongObjectPtr<DFactory> FactoryOwner(Factory);
		std::vector<TStrongObjectPtr<DAssetImportTask>> Tasks;
		std::vector<DAssetImportTask*> Raw;
		for (const auto& File : Filenames)
		{
			TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
			Task->Filename = File; Task->DestinationPath = Destination; Task->Factory = Factory; Task->bAsync = Async;
			const auto Mapping = std::ranges::find(Destinations, File, &std::pair<std::string, std::string>::first);
			if (Mapping != Destinations.end()) Task->DestinationPath = Mapping->second;
			Raw.push_back(Task.Get()); Tasks.push_back(std::move(Task));
		}
		SubmitTasks(Raw, ImportWithFactory, Scene);
		// This API returns concrete successful outputs, so even async-capable adapters
		// must finish before the borrowed result list is returned. Tasks expose polling.
		std::vector<DObject*> Objects;
		std::vector<FStrongObjectPtr> OutputOwners;
		for (auto& Task : Tasks)
		{
			for (auto* Object : Task->GetObjects()) { Objects.push_back(Object); OutputOwners.emplace_back(Object); }
			MarkAsGarbage(Task.Get()); Task.Reset();
		}
		if (Sync && BrowserSync && !Objects.empty()) { const auto Callback = BrowserSync; Callback(Objects); }
		return Objects;
	}
	auto FAssetImportManager::SubmitTasks(std::span<DAssetImportTask* const> Tasks, const FImportWithFactory& ImportWithFactory, bool Scene) -> void
	{
		check(IsInGameThread());
		// Snapshot and retain the entire selection before callbacks can collect or
		// modify the caller's array. Each invocation also snapshots its inputs.
		std::vector<TStrongObjectPtr<DAssetImportTask>> Owners;
		for (auto* Task : Tasks) Owners.emplace_back(Task);
		for (const auto& Owner : Owners)
		{
			if (!Owner) { FFeedbackContext::Get().Warning("ImportAssetTasks supplied an empty task."); continue; }
			const auto Submission = SubmitTask(Owner, &ImportWithFactory, Scene);
			if (!Submission) FFeedbackContext::Get().Error(Submission.error());
		}
	}

	auto FAssetImportManager::ImportAssetAsync(DAssetImportTask& Task)
		-> std::expected<std::shared_ptr<FImportResult>, std::string>
	{
		check(IsInGameThread());
		return SubmitTask(TStrongObjectPtr<DAssetImportTask>(&Task), nullptr, false);
	}

	auto FAssetImportManager::SubmitTask(const TStrongObjectPtr<DAssetImportTask>& Owner,
		const FImportWithFactory* FactoryFallback, bool Scene) -> std::expected<std::shared_ptr<FImportResult>, std::string>
	{
		if (IsEngineExitRequested()) return std::unexpected("Asset import admission closed for engine shutdown.");
		auto* Task = Owner.Get();
		if (!FAssetImportTaskAccess::Begin(*Task)) return std::unexpected("The import task is already running.");
		struct FCompletion
		{
			DAssetImportTask& Task;
			TStrongObjectPtr<DObject> Result;
			~FCompletion() { FAssetImportTaskAccess::CompleteSynchronous(Task, Result); }
		} Completion{*Task};
		TStrongObjectPtr<DAssetImportTask> Inputs(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		Inputs->Filename = Task->Filename;
		Inputs->DestinationPath = Task->DestinationPath;
		Inputs->DestinationName = Task->DestinationName;
		Inputs->bReplaceExisting = Task->bReplaceExisting;
		Inputs->bReplaceExistingSettings = Task->bReplaceExistingSettings;
		Inputs->bAutomated = Task->bAutomated;
		Inputs->bSave = Task->bSave;
		Inputs->bAsync = !FactoryFallback || Task->bAsync;
		Inputs->Factory = Task->Factory;
		Inputs->Options = Task->Options;
		const auto& Filename = Inputs->Filename;
		const auto& Directory = Inputs->DestinationPath;
		const std::string Name = Inputs->DestinationName.empty()
			? StringUtils::SanitizeFileName(std::filesystem::path(Filename).stem().generic_string(), "Asset") : Inputs->DestinationName;
		TStrongObjectPtr<DFactory> Factory(Inputs->Factory.Get());
		if (Filename.empty()) return std::unexpected("A source filename is required for import.");
		const auto ProviderSnapshot = Adapters;
		std::vector<std::shared_ptr<FAdapter>> Candidates;
		for (const auto& Adapter : ProviderSnapshot)
		{
			++Adapter->Dispatches;
			struct FDispatch { size_t& Count; ~FDispatch() { --Count; } } Dispatch{Adapter->Dispatches};
			if (Adapter->Accepts(*Inputs, Scene)) Candidates.push_back(Adapter);
		}
		if (!Candidates.empty())
		{
			if (Candidates.size() != 1) return std::unexpected("Multiple adapters support this import task.");
			++Candidates.front()->Dispatches;
			struct FDispatch { size_t& Count; ~FDispatch() { --Count; } } Dispatch{Candidates.front()->Dispatches};
			auto AsyncResult = Candidates.front()->Create(*Inputs);
			if (!AsyncResult) return std::unexpected(std::move(AsyncResult.error()));
			if (!*AsyncResult) return std::unexpected("The import adapter returned no operation.");
			FAssetImportTaskAccess::Attach(*Task, std::move(*AsyncResult),
				[Task](const FImportResult& Run) { WaitForCompletion(*Task, Run); },
				[this, TaskKey = Owner.GetKey()] {
					std::erase_if(ActiveImports, [TaskKey](const auto& Active) { return Active.Task.GetKey() == TaskKey; });
				});
			const auto Run = Task->GetImportResult();
			ActiveImports.push_back({Candidates.front()->Id, Owner, Inputs, Run});
			FAssetImportTaskAccess::Tick(*Task);
			if (!Inputs->bAsync) (void)Task->GetObjects();
			return Run;
		}
		if (!FactoryFallback) return std::unexpected("No asynchronous import adapter supports this source and factory.");
		if (Scene && !Factory) return std::unexpected("No scene import adapter supports this source and factory.");
		if (!Factory)
		{
			const auto Candidates = DFactory::FindFactoriesByExtension(std::filesystem::path(Filename).extension().generic_string());
			if (Candidates.size() != 1) return std::unexpected("Import requires one unambiguous factory for this source extension.");
			Factory = Cast<DFactory>(NewObject(Candidates.front()->GetClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		}
		if (Factory && Factory->IsClassDefaultObject())
			Factory = Cast<DFactory>(NewObject(Factory->GetClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		if (!Factory) return std::unexpected("The import factory could not be created.");
		FPackagePath PackagePath;
		FTopLevelAssetPath Path;
		std::string Prefix = Directory;
		if (!Prefix.ends_with('/')) Prefix += '/';
		if (!FPackagePath::TryCreate(Prefix + Name, PackagePath) || !FTopLevelAssetPath::TryCreate(PackagePath, Name, Path))
			return std::unexpected("The destination identity is invalid.");
		auto* Object = (*FactoryFallback)(Path, *Factory.Get(), *Inputs.Get());
		if (!Object) return nullptr;
		Completion.Result = Object;
		if (Inputs->bSave)
		{
			auto* Package = Object->GetPackage();
			DEditorLoadingAndSavingUtils::SavePackages(std::span{&Package, 1}, true);
		}
		return nullptr;
	}
}
