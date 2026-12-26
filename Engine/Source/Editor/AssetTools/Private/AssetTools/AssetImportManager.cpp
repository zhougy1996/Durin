#include "AssetTools/AssetImportManager.h"
#include "CoreGlobals.h"
#include "Asset/Load.h"
#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/AssetPath.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Factories/Factory.h"
#include "FileHelpers.h"
#include "Import/AssetDestinationValidation.h"
#include "Import/AssetImportTaskAccess.h"
#include "Misc/FeedbackContext.h"
#include "Misc/StringConvert.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"

namespace Durin::AssetToolsPrivate
{
	auto FAssetImportManager::Register(FAccepts Accepts, FCreate Create) -> uint64
	{
		check(IsInGameThread());
		const auto Id = ++NextAdapterId;
		Adapters.emplace(Id, FAdapter{std::move(Accepts), std::move(Create)});
		return Id;
	}

	auto FAssetImportManager::ForEachActiveImport(auto Visit) -> void
	{
		// Completion can erase this entry and peers, then resubmit the same tasks.
		const auto Last = NextSubmission;
		auto It = ActiveImports.begin();
		while (It != ActiveImports.end() && It->first <= Last)
		{
			const auto Id = It->first;
			const auto Active = It->second;
			Visit(Active);
			It = ActiveImports.upper_bound(Id);
		}
	}

	auto FAssetImportManager::Unregister(uint64 Id) -> void
	{
		check(IsInGameThread());
		const auto Adapter = Adapters.find(Id);
		if (Adapter == Adapters.end()) return;
		requiref(!Adapter->second.bDispatching, "Cannot retire an import adapter from its dispatch callback.");
		Adapters.erase(Adapter);
		ForEachActiveImport([Id](const FActiveImport& Active) {
			if (Active.Adapter == Id) FAssetImportTaskAccess::CancelAndDrain(*Active.Task);
		});
	}

	auto FAssetImportManager::SetBrowserSync(std::function<void(std::span<DObject* const>)> Callback) -> void
	{
		check(IsInGameThread());
		BrowserSync = std::move(Callback);
	}

	auto FAssetImportManager::Shutdown() -> void
	{
		ForEachActiveImport([](const FActiveImport& Active) { FAssetImportTaskAccess::CancelAndDrain(*Active.Task); });

		// Standalone module shutdown can still accept follow-up work from a completion callback.
		while (!ActiveImports.empty()) ActiveImports.rbegin()->second.Task->GetImportResult()->WaitUntilDone();
		BrowserSync = {};
	}

	auto FAssetImportManager::WaitForCompletion(uint64 Submission, const FImportResult& Run) -> void
	{
		check(IsInGameThread());
		const auto Task = ActiveImports.at(Submission).Task;
		while (!Run.IsDone())
		{
			FAssetImportTaskAccess::Tick(*Task, true);
			if (!Run.IsDone()) std::this_thread::yield();
		}
	}

	auto FAssetImportManager::Tick() -> void
	{
		ForEachActiveImport([](const FActiveImport& Active) { FAssetImportTaskAccess::Tick(*Active.Task); });
	}

	auto FAssetImportManager::ImportAssets(std::span<const std::string> Files, std::string_view Destination, DFactory* Factory,
		bool Sync, std::vector<std::pair<std::string, std::string>>* Mappings, bool Async, bool Scene) -> std::vector<DObject*>
	{
		check(IsInGameThread());
		if (IsEngineExitRequested()) return {};
		// Capture all file and destination inputs before invoking the first importer.
		std::span<const std::pair<std::string, std::string>> Destinations;
		if (Mappings) Destinations = *Mappings;
		std::vector<TStrongObjectPtr<DAssetImportTask>> Tasks;
		Tasks.reserve(Files.size());
		for (const auto& File : Files)
		{
			const auto Mapping = std::ranges::find(Destinations, File, &std::pair<std::string, std::string>::first);
			auto& Task = Tasks.emplace_back(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
			Task->Inputs = {.Filename = File, .DestinationPath = Mapping == Destinations.end() ? std::string(Destination) : Mapping->second,
				.bAsync = Async, .Factory = Factory};
		}
		SubmitTasks(Tasks, Scene);
		// This API returns concrete successful outputs, so even async-capable adapters
		// must finish before the borrowed result list is returned. Tasks expose polling.
		std::vector<DObject*> Objects;
		std::vector<TStrongObjectPtr<DObject>> OutputOwners;
		for (auto& Task : Tasks)
		{
			for (auto* Object : Task->GetObjects()) { Objects.push_back(Object); OutputOwners.emplace_back(Object); }
			MarkAsGarbage(Task.Get()); Task.Reset();
		}
		if (Sync && BrowserSync && !Objects.empty()) { const auto Callback = BrowserSync; Callback(Objects); }
		return Objects;
	}

	auto FAssetImportManager::SubmitTasks(std::span<const TStrongObjectPtr<DAssetImportTask>> Tasks, bool Scene) -> void
	{
		check(IsInGameThread());
		for (const auto& Owner : Tasks)
		{
			if (!Owner) { FFeedbackContext::Get().Warning("ImportAssetTasks supplied an empty task."); continue; }
			const auto Submission = SubmitTask(Owner, Scene);
			if (!Submission) FFeedbackContext::Get().Error(Submission.error());
		}
	}

	auto FAssetImportManager::ImportAssetAsync(DAssetImportTask& Task)
		-> std::expected<std::shared_ptr<FImportResult>, std::string>
	{
		check(IsInGameThread());
		return SubmitTask(TStrongObjectPtr<DAssetImportTask>(&Task), false, /*RequireAsyncAdapter=*/true);
	}

	auto FAssetImportManager::SubmitTask(const TStrongObjectPtr<DAssetImportTask>& Owner,
		bool Scene, bool RequireAsyncAdapter) -> std::expected<std::shared_ptr<FImportResult>, std::string>
	{
		if (IsEngineExitRequested()) return std::unexpected("Asset import admission closed for engine shutdown.");
		auto* Task = Owner.Get();
		if (!IsValid(Task)) return std::unexpected("The import task is no longer live.");
		const auto* Inputs = FAssetImportTaskAccess::Begin(*Task, RequireAsyncAdapter);
		if (!Inputs) return std::unexpected("The import task is already running.");
		struct FCompletion
		{
			DAssetImportTask& Task;
			TStrongObjectPtr<DObject> Result;
			~FCompletion() { FAssetImportTaskAccess::CompleteSynchronous(Task, Result); }
		} Completion{*Task};
		const auto& Filename = Inputs->Filename;
		if (Filename.empty()) return std::unexpected("A source filename is required for import.");
		// Callbacks can retire peers. Registrations made during selection join the next submission.
		const auto LastId = NextAdapterId;
		uint64 Match = 0;
		for (auto& [Id, Adapter] : Adapters)
		{
			if (Id > LastId) break;
			const TGuardValue Guard(Adapter.bDispatching, true);
			if (!Adapter.Accepts(*Inputs, Scene)) continue;
			if (Adapters.contains(Match)) return std::unexpected("Multiple adapters support this import task.");
			Match = Id;
		}
		if (const auto Selected = Adapters.find(Match); Selected != Adapters.end())
		{
			const TGuardValue Guard(Selected->second.bDispatching, true);
			auto AsyncResult = Selected->second.Create(*Inputs);
			if (!AsyncResult) return std::unexpected(std::move(AsyncResult.error()));
			if (!*AsyncResult) return std::unexpected("The import adapter returned no operation.");
			const auto Submission = ++NextSubmission;
			ActiveImports.emplace(Submission, FActiveImport{Match, Owner});
			FAssetImportTaskAccess::Attach(*Task, std::move(*AsyncResult),
				[this, Submission](const FImportResult& Run) { WaitForCompletion(Submission, Run); },
				[this, Submission] { ActiveImports.erase(Submission); });
			const auto Run = Task->GetImportResult();
			const bool Wait = !Inputs->bAsync;
			FAssetImportTaskAccess::Tick(*Task);
			if (Wait) (void)Task->GetObjects();
			return Run;
		}
		if (RequireAsyncAdapter) return std::unexpected("No asynchronous import adapter supports this source and factory.");
		const DFactory* Factory = Inputs->Factory.Get();
		if (Scene && !Factory) return std::unexpected("No scene import adapter supports this source and factory.");
		if (!Factory)
		{
			auto Candidate = DFactory::FindFactoryForFile(Filename);
			if (!Candidate) return std::unexpected(std::move(Candidate.error()));
			Factory = *Candidate;
		}
		const auto Name = Inputs->DestinationName.empty()
			? StringUtils::SanitizeFileName(std::filesystem::path(Filename).stem().generic_string(), "Asset") : Inputs->DestinationName;
		auto* Object = CreateWithFactory(Name, Inputs->DestinationPath, nullptr, Factory, {}, Inputs->bReplaceExisting, Inputs);
		if (!Object) return nullptr;
		Completion.Result.Reset(Object);
		if (Inputs->bSave)
		{
			auto* Package = Object->GetPackage();
			DEditorLoadingAndSavingUtils::SavePackages(std::span{&Package, 1}, true);
		}
		return nullptr;
	}

	auto FAssetImportManager::CreateWithFactory(std::string_view AssetName, std::string_view Directory, DClass* Class,
		const DFactory* RequestedFactory, FName CallingContext, bool Overwrite, const FAssetImportInputs* Inputs) -> DObject*
	{
		checkf(IsInGameThread(), "Asset tools creation must run on the game thread.");
		constexpr auto Flags = EObjectFlags::Public | EObjectFlags::Standalone | EObjectFlags::Transactional;
		auto& Feedback = FFeedbackContext::Get();
		auto Reject = [&](std::string_view Message) -> DObject* {
			Feedback.Error(Message);
			return nullptr;
		};

		if (!Class && RequestedFactory) Class = RequestedFactory->GetSupportedClass();
		if (!Class || !Class->IsChildOf(DObject::StaticClass()) || Class->HasAnyClassFlags(EClassFlags::Abstract))
			return Reject("The requested asset class cannot be constructed.");
		const TStrongObjectPtr<const DFactory> Factory(RequestedFactory ? RequestedFactory : DFactory::FindFactory(Class));
		if (RequestedFactory && !Factory) return Reject("The selected factory is no longer live.");
		if (Factory && (!Factory->GetSupportedClass() || !Class->IsChildOf(Factory->GetSupportedClass())))
			return Reject("The selected factory does not support the requested asset class.");
		// Independent imports share the class default. Only configured instances are exclusive.
		const auto* Configured = Factory && !Factory->IsClassDefaultObject() ? Factory.Get() : nullptr;
		if (Configured && !ActiveFactories.insert(Configured).second)
			return Reject("The factory is already executing another invocation.");
		struct FFactoryScope
		{
			std::unordered_set<const DFactory*>& Active;
			const DFactory* Factory;
			~FFactoryScope() { if (Factory) Active.erase(Factory); }
		} FactoryScope{ActiveFactories, Configured};

		std::string PackageName(Directory);
		if (!PackageName.ends_with('/')) PackageName += '/';
		PackageName += AssetName;
		const auto Destination = InspectAssetDestination(PackageName);
		const auto& PackagePath = Destination.AssetPath;
		FTopLevelAssetPath Path;
		if (!FTopLevelAssetPath::TryCreate(PackagePath, AssetName, Path))
			return Reject("The destination identity is invalid.");
		if (!Destination && !Destination.AssetExists()) return Reject(FormatAssetDestinationValidation(Destination));
		std::error_code Error;
		const bool Exists = std::filesystem::exists(Destination.PhysicalPath, Error);
		if (Error == std::errc::not_a_directory) Error.clear(); // The live asset may outlast a temporarily invalid save directory.
		if (Error) return Reject("The destination file could not be inspected: " + Error.message());
		DPackage* Current = FindPackage(PackagePath.GetView());
		if ((Current || Destination.AssetExists() || Exists) && !Overwrite) return Reject("The destination is already occupied.");
		if (Overwrite && !Current && (Destination.AssetExists() || Exists))
		{
			std::optional<UnifiedError::FError> Cause;
			Current = LoadPackage(PackagePath, nullptr, &Cause);
			if (!Current) return Reject(Cause ? Cause->ToString() : "The existing package could not be loaded.");
		}
		const FName Name(Path.GetAssetName());
		const auto* Existing = Current ? Current->FindTopLevelAsset(Name) : nullptr;
		if (Current && (!Existing || Existing->GetClass() != Class))
			return Reject("Replacement requires an existing asset of the same class.");
		TStrongObjectPtr<DObject> PreviousOwner(Current);
		const bool bWasDirty = Current && Current->IsDirty();
		if (Inputs && Inputs->Options && !Factory->SupportsImportOptions(*Inputs->Options))
			return Reject("The selected factory does not support these import options.");
		auto* Package = CreatePreparedPackage(PackagePath);
		if (!Package) return Reject("The destination package could not be prepared.");
		const TStrongObjectPtr<DPackage> CandidateOwner(Package);
		auto Abandon = [&](std::string_view Message) -> DObject* {
			MarkObjectHierarchyAsGarbage(Package);
			RequestGarbageCollection();
			return Message.empty() ? nullptr : Reject(Message);
		};
		if (Current)
			for (auto* Sibling : Current->GetTopLevelAssets())
				if (Sibling->GetFName() != Name && !DuplicateObject(Sibling, Package, Sibling->GetFName()))
					return Abandon("A sibling asset could not be preserved.");

		DObject* Asset = nullptr;
		bool ReportedFailure = false;
		FFeedbackContext FactoryFeedback({}, [&](ELogLevel Level, std::string_view Message) {
			ReportedFailure |= Level >= ELogLevel::Error;
			Feedback.Serialize(Level, Message);
		});
		if (Inputs)
		{
			bool Canceled = false;
			Asset = Factory->FactoryCreateFile(Class, Package, Name, Flags, *Inputs, Existing, &FactoryFeedback, Canceled);
			if (Canceled) Asset = nullptr;
		}
		else if (Factory) Asset = Factory->FactoryCreateNew(Class, Package, Name, Flags, nullptr, &FactoryFeedback, CallingContext);
		else Asset = NewObject(Class, Package, Name, Flags);
		if (!Asset) return Abandon(ReportedFailure ? "" : "The factory did not create an asset.");
		if (Asset->GetClass() != Class || Asset->GetOuter() != Package || Asset->GetFName() != Name
			|| Package->FindTopLevelAsset(Name) != Asset)
			return Abandon("The factory did not produce the requested registered asset.");
		if (FindPackage(PackagePath.GetView()) != Current || (Current && Current->IsDirty() != bWasDirty))
			return Abandon("The destination changed while the factory was executing.");
		if (!Overwrite)
		{
			Error.clear();
			const bool Occupied = std::filesystem::exists(Destination.PhysicalPath, Error);
			if (Error == std::errc::not_a_directory) Error.clear();
			if (Occupied || Error) return Abandon("The destination file changed while the factory was executing.");
		}

		PreviousOwner.Reset();
		FObjectGraphReplacement Publication;
		const FObjectReplacementPackagePair Pair{Current, Package};
		auto Applied = Publication.Prepare(std::span{&Pair, 1});
		if (!Applied) return Abandon(ToString(Applied.error()));
		Applied = Publication.TryCommit();
		if (!Applied)
		{
			Publication.Abort();
			return Reject(ToString(Applied.error()));
		}
		Package->MarkDirty();
		if (!Current || Current->IsNewlyCreated()) Package->MarkAsNewlyCreated();
		require(Publication.Retire());
		return Asset;
	}
}
