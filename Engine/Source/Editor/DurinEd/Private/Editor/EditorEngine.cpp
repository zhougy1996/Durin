#include "FileHelpers.h"
#include "TickableEditorObject.h"
#include "Asset/Load.h"
#include "Asset/PackageCollection.h"
#include "Asset/PackageSerialization.h"
#include "Import/AssetDestinationValidation.h"
#include "EditorModeManager.h"
#include "DObject/DObjectArray.h"
#include "IRendererModule.h"
#include "Rendering/SceneInterface.h"
#include "Toolkits/ToolkitManager.h"
#include "Toolkits/AssetEditorSession.h"
#include "Tickable.h"
#include "Editor/EditorEngine.h"
#include "WorldPartition/WorldPartitionCook.h"
#include "Engine/GameMapsSettings.h"
#include "Tools/EditorToolSubsystem.h"
#include "Notifications/Notification.h"
#include "Notifications/EditorNotificationSubsystem.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"
#include "Thumbnail/ThumbnailManager.h"

#include "Asset/Mutation.h"
#include "Asset/Asset.h"
#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Actors/CameraActor.h"
#include "Components/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Console/ConsoleCommand.h"
#include "Engine/Level.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/World.h"
#include "Editor/IMainFrameModule.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModularFeature.h"
#include "Misc/FeedbackContext.h"
#include "Threading/RunnableThread.h"
#include "Project/Project.h"
#include "Profiling/Profiling.h"
#include "RenderingThread.h"
#include "Mona.h"
#include "Client/SceneViewport.h"
#include "Client/ViewportClient.h"
#include "Application/MonaApplication.h"
#include "Widgets/MWindow.h"
#include "Rendering/MonaRenderer.h"

namespace Durin
{
	DEditorEngine* GEditor = nullptr;

	namespace
	{
		struct FUnpublishedEditorWorld
		{
			DWorld* World;
			~FUnpublishedEditorWorld()
			{
				if (World) { World->CleanupWorld(); MarkObjectHierarchyAsGarbage(World); }
			}
		};
		struct FScopedEditorMapOperation
		{
			bool& Active;
			explicit FScopedEditorMapOperation(bool& InActive) : Active(InActive) { Active = true; }
			~FScopedEditorMapOperation() { Active = false; }
		};

		auto CollectMapPackagesForLoad(const DPackage* CurrentLevelPackage) -> std::vector<TWeakObjectPtr<DPackage>>
		{
			std::vector<TWeakObjectPtr<DPackage>> Packages;
			for (auto* Object : GDObjectArray.GetAll(EObjectQueryScope::LiveOnly))
				if (auto* Package = Cast<DPackage>(Object); Package && Package->IsAssetPackage() && !Package->IsGraphPrivate()
					&& (!Package->IsNewlyCreated() || Package == CurrentLevelPackage)
					&& std::ranges::any_of(Package->GetTopLevelAssets(), [](DObject* Asset) { return Cast<DWorld>(Asset) != nullptr; }))
					Packages.emplace_back(Package);
			return Packages;
		}
	}


	DEditorEngine::DEditorEngine(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer), EditorSubsystems(*this)
	{
		Trans = NewObject<DTransBuffer>(this, "Transactor", EObjectFlags::Transient);
	}

	DEditorEngine::~DEditorEngine()
	{
		if (GEditor == this) GEditor = nullptr;
	}
	auto DEditorEngine::ActivateEditor() -> bool
	{
		CheckGameThread();
		if (bShutdownRequested || !IsValid(this) || GEditor) return false;
		GEditor = this;
		return true;
	}

	auto DEditorEngine::BeginTransaction(std::string_view Description) -> int32
	{ return BeginTransaction({}, Description); }
	auto DEditorEngine::BeginTransaction(std::string_view Context, std::string_view Description, DObject* PrimaryObject) -> int32
	{
		if (!CanTransact()) return -1;
		const auto Index = Trans->Begin(Context, Description);
		if (Index >= 0) Trans->SetPrimaryUndoObject(PrimaryObject);
		return Index;
	}
	auto DEditorEngine::EndTransaction() -> int32 { return Trans ? Trans->End() : 0; }
	auto DEditorEngine::GetCapabilities() const -> FEditorCapabilities
	{
		const bool bReady = !bShutdownRequested && GetStartupState() == EHostStartupState::Ready;
		const bool bRunTools = bReady && !bLoadingEditorMap;
		return {
			.bTick = bReady,
			.bRunTools = bRunTools,
			.bEditWorld = bRunTools && !IsPlaying(),
			.bPresentWorkspace = bReady};
	}
	auto DEditorEngine::CanReplayTransactions() const -> bool
	{
		return !IsPlaying() && !bPlayHistoryCleanupPending && (!EditorWorld || (!EditorWorld->IsShutdownRequested()
			&& EditorWorld->GetPlayState() == EWorldPlayState::Stopped));
	}

	auto DEditorEngine::CanTransact() const -> bool
	{ return GEditor == this && GetCapabilities().bRunTools && Trans && Trans->CanTransact(); }
	auto DEditorEngine::CancelTransaction(int32 StartIndex) -> void { if (Trans) Trans->Cancel(StartIndex); }

	auto DEditorEngine::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Super::AddReferencedObjects(Collector);
		EditorSubsystems.AddReferencedObjects(Collector);
	}

	auto DEditorEngine::InitializeEditorSubsystems() -> void
	{
		CheckGameThread();
		requiref(GEditor == this && !bShutdownRequested && IsValid(this), "Editor subsystem initialization requires the active editor.");

		FModuleManager::Get().LoadModuleChecked("DurinEd");
		if (!bShutdownRequested) EditorSubsystems.Initialize();
	}

	auto DEditorEngine::Init(const FEngineInitContext& Context) -> bool
	{
		CheckGameThread();
		if (bEditorInitStarted || GEditor != this || bShutdownRequested || !IsValid(this))
		{
			DURIN_ERROR("Editor initialization requires the active editor and is one-shot.");
			return false;
		}
		bEditorInitStarted = true;
		StartupState = EHostStartupState::Pending;
		StartupError = Context.ProjectAdmissionError;

		bool bInitialized = InitEditorInternal(Context);
		if (bShutdownRequested && bInitialized)
		{
			DURIN_ERROR("Editor retired during initialization.");
			bInitialized = false;
		}
		if (!bInitialized) RequestShutdown();
		return bInitialized;
	}

	auto DEditorEngine::InitEditorInternal(const FEngineInitContext& InitContext)
		-> bool
	{
		if (!DEngine::Init(InitContext))
			return false;
		EditorWorld = GetWorld();

		MainFrameModule =
			&FModuleManager::LoadModuleChecked<IMainFrameModule>("MainFrame");
		FModuleManager::Get().LoadModuleChecked("DurinMCP");
		InitializeEditorSubsystems();
		if (bShutdownRequested) return false;
		Profiling::SetStartupProjectMode(HasCurrentProject());
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::EditorShellBegin);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Startup.EditorShell");
			MainFrameModule->CreateDefaultMainFrame(*this, InitContext.StartupWindow);
			StartupWindow = InitContext.StartupWindow;
		}
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::EditorShellComplete);


		auto RegisterCommand = [this](FConsoleCommandDesc Desc) {
			if (const FConsoleCommandHandle Handle = FConsoleCommandRegistry::Get().RegisterCommand(std::move(Desc))) ConsoleCommandHandles.push_back(Handle);
		};
		RegisterCommand({"pie.step", "Advances one frame while Play is paused.", "pie.step", [](std::span<const std::string> Args) {
			if (!Args.empty() || !GEditor || !GEditor->IsPlaySessionPaused()) return FConsoleCommandResult::Failure("pie.step requires a paused Play session.");
			GEditor->StepPlaySession();
			return FConsoleCommandResult::Success("Single step requested.");
		}});
		RegisterCommand({"pie.physics", "Enables or disables physics in Play.", "pie.physics <on|off>", [](std::span<const std::string> Args) {
			if (!GEditor || !GEditor->GetPlayWorld() || Args.size() != 1 || (Args[0] != "on" && Args[0] != "off")) return FConsoleCommandResult::Failure("Usage: pie.physics <on|off>");
			const bool bEnabled = Args[0] == "on";
			GEditor->GetPlayWorld()->SetPhysicsSimulationEnabled(bEnabled);
			return FConsoleCommandResult::Success(bEnabled ? "Physics enabled." : "Physics disabled.");
		}});
		const bool bWorkspaceReady = InitializeProjectWorkspace();
		if (bShutdownRequested) return false;
		StartupState = bWorkspaceReady ? EHostStartupState::Ready : EHostStartupState::Failed;
		if (bWorkspaceReady)
		{
			Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::HostReady);
			if (HasCurrentProject()) LoadDefaultMapAtStartup();
		}
		Profiling::TryLogStartupTimingSummary();
		DURIN_DEBUG("Editor services initialized");
		return true;
	}

	auto DEditorEngine::GetStartupCompletion(std::string& OutError) const -> EHostStartupState
	{
		OutError = StartupError;
		if (bShutdownRequested) return EHostStartupState::Pending;
		const auto State = GetStartupState();
		if (State != EHostStartupState::Ready) return State;
		if (!StartupError.empty()) return EHostStartupState::Failed;
		if (InitialLevelPath.IsValid())
		{
			if (!GetWorld() || !GetWorld()->GetRootLevel() || GetWorld()->GetObjectPath() != InitialLevelPath.ToString())
			{
				OutError = "The initial level did not become active or was closed before presentation.";
				return EHostStartupState::Failed;
			}
		}
		if (GetWorld() && GetWorld()->GetRootLevel())
		{
			if (!MainSceneViewport) return EHostStartupState::Pending;
			const auto Window = StartupWindow.lock();
			const auto Presentation = MainSceneViewport->QueryPresentation(GetSceneGeneration(), Window.get());
			if (Presentation == EScenePresentationState::Failed)
			{
				OutError = "The committed initial scene could not render for primary presentation.";
				return EHostStartupState::Failed;
			}
			if (Presentation != EScenePresentationState::Presented) return EHostStartupState::Pending;
		}
		else if (const auto Window = StartupWindow.lock())
		{
			const auto* Renderer = Mona::FMonaApplication::IsInitialized()
				? Mona::FMonaApplication::Get().GetRenderer() : nullptr;
			if (!Renderer || !Renderer->IsWindowPresented(*Window)) return EHostStartupState::Pending;
		}
		else return EHostStartupState::Pending;
		return EHostStartupState::Ready;
	}

	auto DEditorEngine::PrepareEditorWorldTeardown(std::string& Error) -> bool
	{
		try
		{
			if (EditorWorld && OnPrepareMapTeardown.IsBound())
			{
				if (OnPrepareMapTeardown.Execute(Error)) return true;
				if (Error.empty()) Error = "The current level is not ready to be replaced.";
				return false;
			}
			GLevelEditorModeTools(*this).DeactivateAllModes();
			return true;
		}
		catch (const std::exception& Exception) { Error = Exception.what(); }
		catch (...) { Error = "Unable to prepare the current level for teardown."; }
		return false;
	}

	auto DEditorEngine::BroadcastMapChange(DWorld* World, EMapChangeType Type) -> void
	{
		try { MapChanged.Broadcast(World, Type); }
		catch (const std::exception& Exception) { DURIN_ERROR("Map change notification failed: {}", Exception.what()); }
		catch (...) { DURIN_ERROR("Map change notification failed."); }
	}

	auto DEditorEngine::EditorDestroyWorld() -> void
	{
		auto* Previous = EditorWorld.Get();
		BroadcastMapChange(Previous, EMapChangeType::TearDownWorld);
		if (Previous)
		{
			Previous->BeginTearingDown();
			Previous->EndPlay(EEndPlayReason::LevelTransition);
			Previous->CleanupWorld();
		}
		SetWorld(nullptr);
		EditorWorld = nullptr;
		EditedSublevelWorlds.clear();
		EditorLevel = nullptr;
		if (MainScene) { MainScene->Release(); MainScene.reset(); }
		// Consume component removal commands before collecting the old object graph.
		FlushRenderingCommands();
		if (Previous && !Cast<DPackage>(Previous->GetOuter())) MarkObjectHierarchyAsGarbage(Previous);
	}

	auto DEditorEngine::Map_Load(const FSoftObjectPath& Path) -> bool
	{
		std::string Error;
		bool bReplacementStarted = false;
		bool bSucceeded = false;
		try { bSucceeded = LoadEditorMap(Path, Error, false, &bReplacementStarted); }
		catch (const std::exception& Exception) { Error = Exception.what(); }
		catch (...) { Error = "Unknown map loading exception."; }
		if (bReplacementStarted && (!bSucceeded || !GetEditorWorld()) && !bShutdownRequested)
		{
			bSucceeded = false;
			try { if (!NewMap()) Error += " Could not create a blank map."; }
			catch (const std::exception& Exception) { Error += std::format(" Blank map creation failed: {}", Exception.what()); }
			catch (...) { Error += " Blank map creation failed."; }
		}
		if (!bSucceeded) FFeedbackContext::Get().Error(Error.empty() ? "Map loading failed." : Error);
		return bSucceeded;
	}

	auto DEditorEngine::MakeLevelCurrent(DLevelStreaming* Placement, std::string& Error) -> bool
	{
		CheckGameThread();
		Error.clear();
		auto* World = GetEditorWorld();
		if (!World || !World->GetRootLevel() || !GetCapabilities().bEditWorld || IsPlaying()
			|| bLoadingEditorMap || (Trans && (!Trans->CanTransact() || Trans->IsActive())))
		{ Error = "Finish the current edit before selecting a level."; return false; }
		FScopedEditorMapOperation Operation(bLoadingEditorMap);
		auto* Level = World->GetRootLevel();
		if (Placement)
		{
			if (!std::ranges::contains(World->GetStreamingLevels(), Placement, &TObjectPtr<DLevelStreaming>::Get))
			{ Error = "The placement is outside the editor map."; return false; }
			TStrongObjectPtr<DWorld> Source;
			try
			{
				Source = Placement->WorldAsset.LoadSynchronous();
				if (!Source || !World->MountEditorLevel(*Placement, *Source))
				{ Error = "Cannot edit this source map: " + Placement->WorldAsset.ToSoftObjectPath().ToString(); return false; }
			}
			catch (const std::exception& Failure) { Error = Failure.what(); return false; }
			if (!std::ranges::contains(EditedSublevelWorlds, Source.Get(), &TObjectPtr<DWorld>::Get))
			{
				FAssetEditorSession::Activate(Source->GetPackage());
				EditedSublevelWorlds.emplace_back(Source.Get());
			}
			Level = Source->GetPersistentLevel();
		}
		if (Level == World->GetCurrentLevel() || World->SetCurrentLevel(Level)) return true;
		Error = "The selected level is no longer available.";
		return false;
	}

	auto DEditorEngine::GetEditedSublevelPackages(bool bOnlyDirty) const -> std::vector<TWeakObjectPtr<DPackage>>
	{
		std::vector<TWeakObjectPtr<DPackage>> Packages;
		for (const auto& Source : EditedSublevelWorlds)
			if (Source && (!bOnlyDirty || Source->GetPackage()->IsDirty())) Packages.emplace_back(Source->GetPackage());
		return Packages;
	}

	auto DEditorEngine::GetOtherDirtyMapPackagesForLoad() const -> std::vector<TWeakObjectPtr<DPackage>>
	{
		CheckGameThread();
		const auto* CurrentLevel = EditorWorld ? EditorWorld->GetRootLevel() : nullptr;
		const auto* CurrentLevelPackage = CurrentLevel ? CurrentLevel->GetPackage() : nullptr;
		const auto* CurrentMapPackage = EditorWorld ? Cast<DPackage>(EditorWorld->GetOuter()) : nullptr;
		auto Packages = CollectMapPackagesForLoad(CurrentLevelPackage);
		for (const auto& Child : GetEditedSublevelPackages())
			if (!std::ranges::contains(Packages, Child.GetKey(), &TWeakObjectPtr<DPackage>::GetKey)) Packages.push_back(Child);
		std::erase_if(Packages, [CurrentMapPackage, CurrentLevelPackage](const auto& Entry) {
			const auto* Package = Entry.Get();
			return !Package || Package == CurrentMapPackage || Package == CurrentLevelPackage || !Package->IsDirty()
				|| Package->IsPendingKill() || Package->HasAnyObjectFlags(EObjectFlags::Transient);
		});
		return Packages;
	}

	auto DEditorEngine::LoadDefaultMapAtStartup() -> void
	{
		FSoftObjectPath Path;
		std::string Error;
		if (DGameMapsSettings::LoadEditorStartupMap(*GetCurrentProject(), Path, Error))
		{
			if (!Path.IsValid()) return;
			try
			{
				if (LoadEditorMap(Path, Error, true))
				{
					InitialLevelPath = Path;
					return;
				}
			}
			catch (const std::exception& Exception) { Error = Exception.what(); }
			catch (...) { Error = "Unknown map loading exception."; }
		}
		if (bShutdownRequested) return;
		if (Path.IsValid()) Error = std::format("{}: {}", Path.ToString(), Error);
		DURIN_WARN("Could not open the editor startup map. {}", Error);
		GetNotificationManager().Post({.Type = ENotificationType::Warning,
			.Message = "Could not open the editor startup map", .Details = std::move(Error)});
	}

	auto DEditorEngine::LoadEditorMap(const FSoftObjectPath& Path, std::string& Error, bool bStartupMap,
		bool* OutReplacementStarted) -> bool
	{
		CheckGameThread();
		Error.clear();
		if (bShutdownRequested || IsPlaying() || bLoadingEditorMap)
		{ Error = "Map loading requires an idle editor outside Play in Editor."; return false; }
		FScopedEditorMapOperation Operation(bLoadingEditorMap);
		// Startup passes the World path already resolved and checked against the project mount.
		FSoftObjectPath Resolved = Path;
		if (!bStartupMap)
		{
			if (const auto Validation = ResolveLevelPackage(Path.GetPackagePath(), Resolved); !Validation)
			{ Error = Validation.error().ToString(); return false; }
			if (!Path.IsPackage() && Resolved != Path)
			{ Error = "The requested object is not the map package's level."; return false; }
		}
		if (const auto Admission = CheckPackageCollectionAllowed(); !Admission)
		{ Error = Admission.error().ToString(); return false; }
		if (!RendererModule) { Error = "Renderer services are unavailable."; return false; }
		if (!bStartupMap)
		{
			if (!PrepareEditorWorldTeardown(Error)) return false;
			// Preparation can change admission before the current World is retired.
			if (bShutdownRequested || IsPlaying())
			{ Error = "Map loading requires an idle editor outside Play in Editor."; return false; }
			if (const auto Admission = CheckPackageCollectionAllowed(); !Admission)
			{ Error = Admission.error().ToString(); return false; }
			if (!RendererModule) { Error = "Renderer services are unavailable."; return false; }
		}
		if (Trans && (!Trans->CanTransact() || (!bStartupMap && Trans->IsActive())))
		{
			Error = bStartupMap ? "Loading the map requires available transaction history."
				: "Finish the current transaction or recovery before opening a level.";
			return false;
		}
		if (OutReplacementStarted) *OutReplacementStarted = true;
		if (Trans) Trans->Reset("Loading map");
		if (!bStartupMap)
		{
			const auto* CurrentLevel = EditorWorld ? EditorWorld->GetRootLevel() : nullptr;
			const auto* CurrentLevelPackage = CurrentLevel ? CurrentLevel->GetPackage() : nullptr;
			const auto PreviousPackage = CurrentLevelPackage ? CurrentLevelPackage->GetPackagePathIdentity() : FPackagePath{};
			auto Packages = CollectMapPackagesForLoad(CurrentLevelPackage);
			std::vector<FPackagePath> DepartingChildren;
			for (const auto& Child : GetEditedSublevelPackages())
				if (auto* Package = Child.Get())
				{
					DepartingChildren.push_back(Package->GetPackagePathIdentity());
					if (!std::ranges::contains(Packages, Child.GetKey(), &TWeakObjectPtr<DPackage>::GetKey)) Packages.push_back(Child);
				}
			EditorDestroyWorld();
			const auto Collection = CollectPackageExports(Packages);
			if (!Collection.Admission) { Error = Collection.Admission.error().ToString(); return false; }
			for (const auto& Referenced : Collection.ReferencedPackages)
				if (Referenced == Resolved.GetPackagePath() || Referenced == PreviousPackage || std::ranges::contains(DepartingChildren, Referenced))
					Error += Referenced.ToString() + " remains referenced.\n";
			if (!Error.empty()) return false;
		}
		std::optional<UnifiedError::FError> LoadError;
		TStrongObjectPtr<DWorld> World(LoadObject<DWorld>(Resolved, nullptr, &LoadError));
		if (!World || !World->GetPersistentLevel()) { Error = LoadError ? LoadError->ToString() : "Map package contains no level."; return false; }
		auto Scene = RendererModule->CreateScene();
		if (!Scene) { Error = "Map scene creation failed."; return false; }
		FUnpublishedEditorWorld Unpublished{World.Get()};
		World->SetWorldType(EWorldType::Editor);
		World->SetRenderScene(Scene.get());
		World->InitializeSubsystems(this);
		if (bShutdownRequested || World->IsShutdownRequested() || !World->SetRootLevel(World->GetPersistentLevel()))
		{ Error = "Map world initialization failed."; return false; }
		AdoptSceneWorld(World.Get(), std::move(Scene), GetSceneGeneration() + 1);
		Unpublished.World = nullptr;
		BroadcastMapChange(World.Get(), EMapChangeType::LoadMap);
		return true;
	}

	auto DEditorEngine::NewMap() -> DWorld*
	{
		CheckGameThread();
		if (bShutdownRequested || IsPlaying() || bLoadingEditorMap || !RendererModule) return nullptr;
		FScopedEditorMapOperation Operation(bLoadingEditorMap);
		if (EditorWorld)
		{
			if (Trans && !Trans->CanTransact()) return nullptr;
			std::string Error;
			if (!PrepareEditorWorldTeardown(Error))
			{
				FFeedbackContext::Get().Error(Error);
				return nullptr;
			}
			if (bShutdownRequested || IsPlaying() || !RendererModule
				|| (Trans && (!Trans->CanTransact() || Trans->IsActive()))) return nullptr;
			if (Trans) Trans->Reset("New map");
			EditorDestroyWorld();
		}
		auto Scene = RendererModule->CreateScene();
		if (!Scene) return nullptr;
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>(this, {}));
		FUnpublishedEditorWorld Unpublished{World.Get()};
		World->SetWorldType(EWorldType::Editor);
		World->SetRenderScene(Scene.get());
		World->InitializeSubsystems(this);
		auto* Level = World->InitializePersistentLevel();
		if (bShutdownRequested || World->IsShutdownRequested() || !World->SetRootLevel(Level)) return nullptr;
		AdoptSceneWorld(World.Get(), std::move(Scene), GetSceneGeneration() + 1);
		Unpublished.World = nullptr;
		BroadcastMapChange(World.Get(), EMapChangeType::NewMap);
		return World.Get();
	}

	auto DEditorEngine::CloseMap(std::string& Error) -> bool
	{
		CheckGameThread();
		Error.clear();
		if (bShutdownRequested || IsPlaying() || bLoadingEditorMap)
		{ Error = "Closing the level requires an idle editor outside Play in Editor."; return false; }
		if (!EditorWorld || !EditorWorld->GetRootLevel()) return true;
		auto* Package = Cast<DPackage>(EditorWorld->GetOuter());
		auto DepartingMaps = GetEditedSublevelPackages();
		if (Package && Package->IsAssetPackage()) DepartingMaps.emplace_back(Package);
		if (!DepartingMaps.empty())
		{
			if (const auto Admission = CheckPackageCollectionAllowed(); !Admission)
			{ Error = Admission.error().ToString(); return false; }
		}
		const FScopedEditorMapOperation Operation(bLoadingEditorMap);
		if (Trans && !Trans->CanTransact())
		{ Error = "Closing the map requires available transaction history."; return false; }
		if (!PrepareEditorWorldTeardown(Error)) return false;
		if (bShutdownRequested || IsPlaying() || (Trans && (!Trans->CanTransact() || Trans->IsActive())))
		{ Error = "Closing the level requires an idle editor outside Play in Editor."; return false; }
		if (!DepartingMaps.empty())
		{
			if (const auto Admission = CheckPackageCollectionAllowed(); !Admission)
			{ Error = Admission.error().ToString(); return false; }
		}
		if (Trans) Trans->Reset("Closing map");
		try
		{
			EditorDestroyWorld();
		}
		catch (const std::exception& Exception)
		{
			Error = Exception.what();
			return false;
		}
		BroadcastMapChange(nullptr, EMapChangeType::CloseMap);
		if (!DepartingMaps.empty())
		{
			const auto Collection = CollectPackageExports(DepartingMaps);
			if (!Collection.Admission) { Error = Collection.Admission.error().ToString(); return false; }
			if (!Collection.ReferencedPackages.empty())
			{ Error = Collection.ReferencedPackages.front().ToString() + " remains referenced after closing."; return false; }
		}
		return true;
	}

	auto DEditorEngine::SaveMapAs(const FPackagePath& Path, std::string& Error) -> bool
	{
		CheckGameThread();
		Error.clear();
		auto* World = EditorWorld.Get();
		auto* Current = World ? World->GetRootLevel() : nullptr;
		if (!Current || Current != World->GetPersistentLevel() || bShutdownRequested || IsPlaying() || bLoadingEditorMap || World->IsShutdownRequested()
			|| (Trans && (!Trans->CanTransact() || Trans->IsActive())))
		{ Error = "Save As requires an idle current level."; return false; }
		const auto Destination = InspectAssetDestination(Path.GetView());
		std::error_code FilesystemError;
		if (!Destination || Destination.AssetExists() || FindPackage(Path.GetView()) || std::filesystem::exists(Destination.PhysicalPath, FilesystemError)
			|| FilesystemError)
		{ Error = "The destination level package is invalid or occupied."; return false; }

		const FScopedEditorMapOperation Operation(bLoadingEditorMap);
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		if (!Package) { Error = "The destination level package could not be created."; return false; }
		const auto Copy = DuplicateObject(World, Package.Get(), FName(Path.GetPackageName()));
		if (!Copy)
		{
			Error = ToString(Copy.error());
			MarkObjectHierarchyAsGarbage(Package.Get());
			return false;
		}
		TStrongObjectPtr<DWorld> Saved(*Copy);
		check(Saved);
		Saved->ClearFlags(EObjectFlags::Transient);
		Saved->SetFlags(EObjectFlags::Public | EObjectFlags::Standalone | EObjectFlags::Transactional);
		const auto Write = DEditorLoadingAndSavingUtils::SavePackage(Package.Get());
		if (!Write)
		{
			Error = Write.Error ? Write.Error->ToString() : "The new level package could not be saved.";
			if (Write.State == EPackageWriteState::NotCommitted) MarkObjectHierarchyAsGarbage(Package.Get());
			return false;
		}

		auto Scene = RendererModule->CreateScene();
		if (!Scene) { Error = "The map was saved but scene creation failed."; return false; }
		FUnpublishedEditorWorld Unpublished{Saved.Get()};
		Saved->SetWorldType(EWorldType::Editor);
		Saved->SetRenderScene(Scene.get());
		Saved->InitializeSubsystems(this);
		if (!Saved->SetRootLevel(Saved->GetPersistentLevel()))
		{ Error = "The saved map could not be activated."; return false; }
		if (!PrepareEditorWorldTeardown(Error)) return false;
		BroadcastMapChange(World, EMapChangeType::TearDownWorld);
		if (bShutdownRequested || IsPlaying() || World->IsShutdownRequested() || World->GetRootLevel() != Current
			|| (Trans && (!Trans->CanTransact() || Trans->IsActive())))
		{ Error = "The map was saved but could not be activated."; return false; }
		if (Trans) Trans->Reset("Save map as");
		AdoptSceneWorld(Saved.Get(), std::move(Scene), GetSceneGeneration() + 1);
		Unpublished.World = nullptr;
		BroadcastMapChange(Saved.Get(), EMapChangeType::SaveMapAs);
		return true;
	}

	auto DEditorEngine::AdoptSceneWorld(DWorld* World, FScenePtr Scene, uint64 Generation) -> void
	{
		check(!IsPlaying());
		Super::AdoptSceneWorld(World, std::move(Scene), Generation);
		EditorWorld = World;
	}

	auto DEditorEngine::Tick(float DeltaSeconds, bool bIdleMode) -> void
	{
		if (bShutdownRequested || !std::isfinite(DeltaSeconds) || DeltaSeconds < 0.0f) return;
		if (!GetCapabilities().bTick) return;

		FTickableEditorObject::TickObjects(*this, DeltaSeconds);
		if (bShutdownRequested) return;

		if (auto* Tools = GetCapabilities().bRunTools ? GetEditorSubsystem<DEditorToolSubsystem>() : nullptr)
		{
			Tools->TickTools();
			if (bShutdownRequested) return;
			Tools->TickScripts();
		}
		if (bShutdownRequested) return;
		ReleaseRetiredPlaySessions();
		if (IsPlayingInNewWindow() && PlayWindow)
		{
			const auto& Windows = Mona::FMonaApplication::Get().GetWindows();
			if (!std::ranges::contains(Windows, PlayWindow))
			{
				ReleasePlayMouseCapture();
				StopPlaySession();
			}
		}
		bool bAWorldTicked = false;
		ELevelTick TickType = LEVELTICK_ViewportsOnly;
		if (EditorWorld && EditorWorld.Get() != GetWorld())
		{
			EditorWorld->Tick({.DeltaSeconds = DeltaSeconds});
			bAWorldTicked = true;
		}
		if (bShutdownRequested) return;
		if (auto* World = GetWorld())
		{
			bAWorldTicked = true;
			if (World->GetWorldType() == EWorldType::Game || World->GetWorldType() == EWorldType::PIE)
				TickType = LEVELTICK_All;
		}
		DEngine::Tick(DeltaSeconds, bIdleMode);
		if (bShutdownRequested) return;
		if (bAWorldTicked) FTickableGameObject::TickObjects(nullptr, TickType, false, DeltaSeconds);
		if (bShutdownRequested) return;
		if (auto* AssetEditors = GetEditorSubsystem<DAssetEditorSubsystem>()) AssetEditors->HandleTicker(DeltaSeconds);
		if (bShutdownRequested) return;
		if (MainFrameModule) MainFrameModule->TickMainFrame(DeltaSeconds);
		if (bShutdownRequested) return;
		if (auto* Notifications = GetEditorSubsystem<DEditorNotificationSubsystem>()) Notifications->Tick(DeltaSeconds);
	}

	auto DEditorEngine::CheckEditorSubsystemUpdate() -> void
	{
		CheckGameThread();
		requiref(GEditor == this && !bShutdownRequested
			&& !IsGarbageCollecting() && !IsModularFeatureDispatching(),
			"Editor subsystem update requires an active host outside GC and feature dispatch.");
	}
	auto DEditorEngine::AddRegisteredEditorSubsystems() -> void
	{
		CheckEditorSubsystemUpdate();

		EditorSubsystems.AddRegisteredSubsystems();
	}

	auto DEditorEngine::AddEditorSubsystem(DClass* Type) -> DEditorSubsystem*
	{
		CheckEditorSubsystemUpdate();

		return EditorSubsystems.AddSubsystem(Type);
	}
	auto DEditorEngine::RemoveEditorSubsystem(DClass* Type) -> void
	{
		CheckEditorSubsystemUpdate();

		EditorSubsystems.RemoveSubsystem(Type);
	}
	auto DEditorEngine::RemoveEditorSubsystems(FName Provider) -> void
	{
		// Startup rollback and completed host teardown have no live instances to remove.
		if (!EditorSubsystems.HasProvider(Provider)) return;
		CheckEditorSubsystemUpdate();

		EditorSubsystems.RemoveSubsystems(Provider);
	}

	auto DEditorEngine::RequestSubsystemDeinitialization() -> void
	{
		// These consumers own their asynchronous work and retained callbacks.
		if (auto* Tools = GetEditorSubsystem<DEditorToolSubsystem>()) Tools->RequestShutdown();
		if (auto* Notifications = GetEditorSubsystem<DEditorNotificationSubsystem>()) Notifications->RequestShutdown();
		if (EditorWorld) EditorWorld->BeginTearingDown();
		if (PlayWorld) PlayWorld->BeginTearingDown();
		Super::RequestSubsystemDeinitialization();
	}

	auto DEditorEngine::ShutdownHostConsumers() -> void
	{
		TeardownPlaySession();
		if (Trans) Trans->Cancel();
		if (EditorWorld) EditorWorld->CleanupWorld();
		EditedSublevelWorlds.clear();
		StartupWindow.reset();
		InitialLevelPath = {};
		if (MainFrameModule) MainFrameModule->DestroyMainFrame();
		EditorSubsystems.Deinitialize();
		// Release thumbnail scenes while the renderer and UObject services are alive.
		GetDefaultThumbnailManager().ReleasePreviewResources();
	}

	auto DEditorEngine::PreExit() -> void
	{
		requiref(!EditorSubsystems.IsPopulating(), "PreExit cannot run from subsystem lifecycle callbacks.");
		Super::PreExit();
		if (bShutdownComplete && GEditor == this) GEditor = nullptr;
	}

	auto DEditorEngine::BeginDestroy() -> void
	{
		PreExit();
		if (Trans)
		{
			Trans->BeginDestroy();
			Trans = nullptr;
		}
		for (const uint64 Handle : ConsoleCommandHandles) FConsoleCommandRegistry::Get().UnregisterCommand(Handle);
		ConsoleCommandHandles.clear();
		MainFrameModule = nullptr;
		StartupWindow.reset();
		InitialLevelPath = {};
		EditorLevel = nullptr;
		EditorWorld = nullptr;
		DEngine::BeginDestroy();
		// The base teardown drains the rendering thread before releasing the scene.
		ReleaseRetiredPlaySessions(true);
	}

	auto DEditorEngine::GetPlayViewportRenderSettingsClient() -> FViewportClient*
	{
		return PlayWindowViewportClient.get();
	}
	auto DEditorEngine::GetEditorWorldContext() const -> const FWorldContext&
	{
		const auto* Context = GetWorldContextFromWorld(EditorWorld.Get());
		checkf(Context, "The editor World is not initialized.");
		return *Context;
	}
	auto DEditorEngine::GetPIEWorldContext() const -> const FWorldContext*
	{ return GetWorldContextFromWorld(PlayWorld.Get()); }

	auto DEditorEngine::InitializePlayWindowViewportClient(
		const FViewportClient* SourceClient) -> void
	{
		PlayWindowViewportClient = std::make_unique<FViewportClient>();
		if (SourceClient != nullptr)
			PlayWindowViewportClient->SetViewSettings(SourceClient->GetViewSettings());
	}

	auto DEditorEngine::StartPlaySession(DLevel* SourceLevel, std::string* OutError) -> bool
	{
		FPlayRequest Request;
		Request.SourceLevel = SourceLevel;
		return StartPlaySession(Request, OutError);
	}

	auto DEditorEngine::StartPlaySession(const FPlayRequest& Request, std::string* OutError) -> bool
	{
		if (!GetCapabilities().bRunTools) return false;

		DLevel* SourceLevel = Request.SourceLevel;
		if (OutError) OutError->clear();
		if (PlayState != EPlayState::Stopped)
		{
			if (OutError) *OutError = "A Play session is already active.";
			return false;
		}
		auto* Root = EditorWorld ? EditorWorld->GetRootLevel() : nullptr;
		if (!Root || Root != EditorWorld->GetPersistentLevel() || !SourceLevel
			|| (SourceLevel != Root && SourceLevel != EditorWorld->GetCurrentLevel()))
		{
			if (OutError) *OutError = "The current editor level is not available for Play.";
			return false;
		}
		if (bPlayHistoryCleanupPending) ReleaseRetiredPlaySessions();
		if (!Trans || !Trans->CanTransact() || Trans->IsActive() || bPlayHistoryCleanupPending)
		{
			if (OutError) *OutError = "Play cannot start while transaction history is busy or requires recovery.";
			return false;
		}

		PlayState = EPlayState::Starting;
		ReleasePlayMouseCapture();
		ClearGameInputWindow();
		// A dedicated package identifies this graph independently of runtime world type.
		auto* PlayPackage = NewObject<DPackage>(nullptr, MakeUniqueObjectName(nullptr, DPackage::StaticClass(), "/Temp/PIE/PlaySession"), EObjectFlags::Transient);
		TStrongObjectPtr<DPackage> PackageGuard(PlayPackage);
		PlayPackage->SetPlayInEditor(true);
		EditorToPlayObjects.clear();
		const auto Copy = StaticDuplicateObjectEx({.SourceObject = EditorWorld.Get(), .DestOuter = PlayPackage,
			.DestName = FName("PlayWorld"), .CreatedObjects = &EditorToPlayObjects, .DuplicateMode = EDuplicateMode::PIE});
		if (!Copy)
		{
			if (OutError) *OutError = ToString(Copy.error());
			MarkObjectHierarchyAsGarbage(PlayPackage);
			EditorToPlayObjects.clear();
			PlayState = EPlayState::Stopped;
			return false;
		}
		DWorld* NewPlayWorld = static_cast<DWorld*>(*Copy);
		TStrongObjectPtr<DWorld> ConstructionGuard(NewPlayWorld);
		NewPlayWorld->SetWorldType(EWorldType::PIE);
		NewPlayWorld->SetRenderScene(GetMainScene());
		struct FInitializationCleanup
		{
			DEditorEngine& Editor;
			DWorld* World;
			~FInitializationCleanup()
			{
				if (!World) return;
				World->CleanupWorld();
				Editor.EditorToPlayObjects.clear();
				Editor.PlayState = EPlayState::Stopped;
				Editor.RetiredPlayWorlds.emplace_back(World);
				Editor.RetiredPlayLevels.emplace_back(nullptr);
				Editor.RetiredPlayFences.emplace_back();
				Editor.bPlayHistoryCleanupPending = true;
				Editor.ReleaseRetiredPlaySessions();
			}
		} InitializationCleanup{*this, NewPlayWorld};
		try { FWorldPartitionCook::PreparePlayWorld(*EditorWorld, *NewPlayWorld, EditorToPlayObjects); }
		catch (const std::exception& Error)
		{
			if (OutError) *OutError = Error.what();
			return false;
		}
		NewPlayWorld->InitializeSubsystems(this);
		if (bShutdownRequested || NewPlayWorld->IsShutdownRequested())
		{
			if (OutError) *OutError = "Play World retired during initialization.";
			return false;
		}
		DLevel* PlayLevel = NewPlayWorld->GetPersistentLevel();
		if (!PlayLevel)
		{
			if (OutError) *OutError = "The Play World has no PersistentLevel.";
			return false;
		}
		const auto Mode = ResolveWorldGameMode(*NewPlayWorld, Request.GameMode);
		if (!Mode)
		{
			if (OutError) *OutError = Mode.Result.Message;
			return false;
		}

		EditorLevel = Root;
		EditorPlacementsBeforePlay.clear();
		for (const auto& Entry : EditorWorld->GetStreamingLevels())
			if (Entry && Entry->IsLevelVisible())
				EditorPlacementsBeforePlay.push_back({Entry.Get(), Entry->GetLoadedLevel() == EditorWorld->GetCurrentLevel()});
		PlayWorld = NewPlayWorld;
		PlayDestination = Request.Destination;
		PlayToEditorObjects.clear();
		for (const auto& [EditorObject, PlayObject] : EditorToPlayObjects) PlayToEditorObjects.emplace_back(FObjectKey(PlayObject), FObjectKey(EditorObject));
		EditorWorld->SetRootLevel(nullptr, false);
		SetWorld(NewPlayWorld);
		if (!NewPlayWorld->SetRootLevel(PlayLevel))
		{
			RestoreEditorLevelsAfterPlay(EditorLevel.Get());
			PlayWorld = nullptr;
			EditorLevel = nullptr;
			EditorToPlayObjects.clear();
			PlayToEditorObjects.clear();
			if (OutError) *OutError = "Could not activate the duplicated Play level.";
			return false;
		}
		InitializationCleanup.World = nullptr;
		NewPlayWorld->SetPhysicsSimulationEnabled(Request.bSimulatePhysics);
		AActor* ViewTargetOverride = nullptr;
		if (Request.StartLocation == EPlayStartLocation::EditorCamera)
		{
			ACameraActor* Camera = PlayLevel->SpawnActor<ACameraActor>("PIE_EditorCamera");
			if (!Camera || !Camera->GetCameraComponent())
			{
				StopPlaySession();
				if (OutError) *OutError = "Could not create the Play From Camera viewpoint.";
				return false;
			}
			Camera->GetCameraComponent()->SetLookAt(Request.CameraLocation, Request.CameraTarget);
			PlayLevel->SetPrimaryCameraActor(Camera);
			ViewTargetOverride = Camera;
		}

		if (Request.Destination == EPlayDestination::NewWindow)
		{
			PreviousSceneViewport = GetMainSceneViewport();
			InitializePlayWindowViewportClient(
				PreviousSceneViewport ? PreviousSceneViewport->GetViewportClient() : nullptr);
			PlayWindow = std::make_shared<MWindow>();
			PlayWindow->SetTitle("Durin Play");
			PlayWindow->ReshapeWindow({160.0f, 160.0f}, {1280.0f, 720.0f});
			Mona::FMonaApplication::Get().AddWindow(PlayWindow, true);
			Mona::FMonaApplication::Get().GetRenderer()->CreateViewport(PlayWindow);
			PlayWindowViewport = FSceneViewport::CreateWindowBacked(
				PlayWindowViewportClient.get(), PlayWindow);
			SetMainSceneViewport(PlayWindowViewport);
			SetGameInputWindow(PlayWindow->GetNativeWindow());
		}

		if (!Trans->CanTransact() || Trans->IsActive())
		{
			if (OutError) *OutError = "Transaction history became unavailable while starting Play.";
			StopPlaySession();
			return false;
		}
		Trans->SetUndoBarrier();
		bPlayUndoBarrier = true;
		NewPlayWorld->BeginPlay({
			.GameModeClass = Mode.GameModeClass,
			.ViewTargetOverride = ViewTargetOverride});
		if (NewPlayWorld->GetPlayState() != EWorldPlayState::Playing)
		{
			StopPlaySession();
			if (OutError) *OutError = "The Play World could not begin play. See World diagnostics for details.";
			return false;
		}
		PlayState = EPlayState::Playing;
		return true;
	}

	auto DEditorEngine::StopPlaySession() -> void
	{
		if (bApplyingPlayChanges)
		{
			bStopAfterApply = true;
			return;
		}
		if (PlayState == EPlayState::Stopped || PlayState == EPlayState::Stopping) return;
		DLevel* LevelToRestore = EditorLevel.Get();
		TeardownPlaySession();
		RestoreEditorLevelsAfterPlay(LevelToRestore);
	}

	auto DEditorEngine::RestoreEditorLevelsAfterPlay(DLevel* Root) -> void
	{
		auto Placements = std::exchange(EditorPlacementsBeforePlay, {});
		auto* World = EditorWorld.Get();
		SetWorld(World);
		if (!World || !Root || bShutdownRequested || World->IsShutdownRequested() || !World->SetRootLevel(Root, false)) return;
		for (const auto& Saved : Placements)
		{
			auto* Entry = Saved.Placement.Get();
			if (!Entry) continue;
			// EditedSublevelWorlds retains the original source, including unsaved edits.
			auto* Source = Entry->WorldAsset.Get();
			try
			{
				if (Source && World->MountEditorLevel(*Entry, *Source))
				{
					if (Saved.bCurrent) World->SetCurrentLevel(Entry->GetLoadedLevel());
					continue;
				}
				DURIN_WARN("Could not restore editor placement {} after Play.", Entry->GetObjectPath());
			}
			catch (const std::exception& Error)
			{
				DURIN_WARN("Could not restore editor placement {} after Play: {}", Entry->GetObjectPath(), Error.what());
			}
		}
	}

	auto DEditorEngine::TeardownPlaySession() -> void
	{
		if (PlayState == EPlayState::Stopped) return;
		PlayState = EPlayState::Stopping;
		ReleasePlayMouseCapture();
		ClearGameInputWindow();
		DWorld* WorldToDestroy = PlayWorld.Get();
		DLevel* LevelToDestroy = WorldToDestroy ? WorldToDestroy->GetRootLevel() : nullptr;
		if (WorldToDestroy)
		{
			WorldToDestroy->EndPlay(EEndPlayReason::EndPlayInEditor);
			WorldToDestroy->SetRootLevel(nullptr, false);
			WorldToDestroy->CleanupWorld();
		}
		std::unique_ptr<FRenderCommandFence> RetirementFence;
		if (WorldToDestroy && GRenderingThread)
		{
			// Do not make the UI thread wait for Vulkan here. The retired object graph
			// keeps proxy source data alive until this fence passes the queued removals.
			RetirementFence = std::make_unique<FRenderCommandFence>();
			RetirementFence->BeginFence();
		}
		SetWorld(nullptr);
		if (PlayDestination == EPlayDestination::NewWindow)
		{
			SetMainSceneViewport(PreviousSceneViewport);
			if (PlayWindow)
			{
				const auto& Windows = Mona::FMonaApplication::Get().GetWindows();
				if (std::ranges::contains(Windows, PlayWindow)) Mona::FMonaApplication::Get().RequestDestroyWindow(PlayWindow);
			}
			PlayWindowViewport.reset();
			PlayWindowViewportClient.reset();
			PlayWindow.reset();
			PreviousSceneViewport.reset();
		}
		PlayWorld = nullptr;
		EditorLevel = nullptr;
		EditorToPlayObjects.clear();
		PlayToEditorObjects.clear();
		if (WorldToDestroy)
		{
			RetiredPlayWorlds.emplace_back(WorldToDestroy);
			RetiredPlayLevels.emplace_back(LevelToDestroy);
			RetiredPlayFences.emplace_back(std::move(RetirementFence));
		}
		bPlayHistoryCleanupPending = true;
		PlayState = EPlayState::Stopped;
		PlayDestination = EPlayDestination::EmbeddedViewport;
		ReleaseRetiredPlaySessions();
	}

	auto DEditorEngine::ReleaseRetiredPlaySessions(bool bReleaseAll) -> void
	{
		if (bPlayHistoryCleanupPending)
		{
			if (Trans)
			{
				// Keep the PIE graph resolvable while another recorder or callback owns history.
				if (!Trans->CanTransact() || Trans->IsActive()) return;
				if (Trans->ContainsPieObjects()) Trans->Reset("Undo history contains Play-in-Editor objects");
				else if (bPlayUndoBarrier) Trans->RemoveUndoBarrier();
			}
			bPlayUndoBarrier = false;
			bPlayHistoryCleanupPending = false;
		}
		check(RetiredPlayWorlds.size() == RetiredPlayLevels.size());
		check(RetiredPlayWorlds.size() == RetiredPlayFences.size());
		for (size_t Index = RetiredPlayFences.size(); Index-- > 0;)
		{
			const FRenderCommandFence* Fence = RetiredPlayFences[Index].get();
			if (!bReleaseAll && Fence && !Fence->IsFenceComplete()) continue;
			if (DWorld* World = RetiredPlayWorlds[Index].Get()) MarkObjectHierarchyAsGarbage(World->GetPackage() ? static_cast<DObject*>(World->GetPackage()) : World);
			RetiredPlayFences.erase(RetiredPlayFences.begin() + Index);
			RetiredPlayLevels.erase(RetiredPlayLevels.begin() + Index);
			RetiredPlayWorlds.erase(RetiredPlayWorlds.begin() + Index);
		}
	}

	auto DEditorEngine::SetPlaySessionPaused(bool bPaused) -> void
	{
		if (PlayState != EPlayState::Playing && PlayState != EPlayState::Paused) return;
		if (bPaused) ReleasePlayMouseCapture();
		if (PlayWorld) PlayWorld->SetPaused(bPaused);
		PlayState = bPaused ? EPlayState::Paused : EPlayState::Playing;
	}

	auto DEditorEngine::StepPlaySession() -> void
	{
		if (PlayState != EPlayState::Paused || !PlayWorld) return;
		ReleasePlayMouseCapture();
		PlayWorld->RequestSingleStep();
	}

	auto DEditorEngine::UpdateEmbeddedPlayMouseTarget(
		const std::shared_ptr<FGenericWindow>& Window,
		bool bFocused,
		bool bCaptureClicked) -> void
	{
		if (!IsPlaying() || IsPlayingInNewWindow()) return;
		if (!Window)
		{
			ReleasePlayMouseCapture();
			ClearGameInputWindow();
			return;
		}
		SetGameInputWindow(Window);
		if (!bFocused)
		{
			SuspendPlayMouseCapture();
			return;
		}
		if (MouseCaptureState == EMouseCaptureState::Suspended)
			MouseCaptureState = EMouseCaptureState::Released;
		if (bCaptureClicked) RequestPlayMouseCapture(Window);
	}

	auto DEditorEngine::RequestPlayMouseCapture(const std::shared_ptr<FGenericWindow>& Window) -> bool
	{
		if (!Window || PlayState != EPlayState::Playing || !Window->IsFocused()) return false;
		if (GameInputWindow.lock() != Window) SetGameInputWindow(Window);
		if (MouseCaptureState == EMouseCaptureState::Captured
			&& CapturedMouseWindow.lock() == Window) return true;
		ReleasePlayMouseCapture();
		CapturedMouseWindow = Window;
		Window->SetCursorMode(ECursorMode::Captured);
		ResetGameInputMouse();
		SetGameInputEnabled(true);
		MouseCaptureState = EMouseCaptureState::Captured;
		return true;
	}

	auto DEditorEngine::ReleasePlayMouseCapture() -> void
	{
		if (const std::shared_ptr<FGenericWindow> Window = CapturedMouseWindow.lock())
		{
			Window->SetCursorMode(ECursorMode::Free);
		}
		CapturedMouseWindow.reset();
		SetGameInputEnabled(false);
		MouseCaptureState = EMouseCaptureState::Released;
	}

	auto DEditorEngine::SuspendPlayMouseCapture() -> void
	{
		const bool bWasCaptured = MouseCaptureState == EMouseCaptureState::Captured;
		ReleasePlayMouseCapture();
		if (bWasCaptured) MouseCaptureState = EMouseCaptureState::Suspended;
	}

	auto DEditorEngine::HandleGameInputWindowFocus(
		const std::shared_ptr<FGenericWindow>& Window,
		bool bFocused) -> void
	{
		if (!bFocused && GameInputWindow.lock() == Window) SuspendPlayMouseCapture();
		else if (bFocused && MouseCaptureState == EMouseCaptureState::Suspended)
			MouseCaptureState = EMouseCaptureState::Released;
	}

	auto DEditorEngine::HandleGameInputWindowClose(const std::shared_ptr<FGenericWindow>& Window) -> void
	{
		if (GameInputWindow.lock() == Window) ReleasePlayMouseCapture();
	}

	auto DEditorEngine::HandleGameInputKeyDown(
		const std::shared_ptr<FGenericWindow>&,
		EKey Key,
		bool bRepeat) -> bool
	{
		if (Key != EKey::Escape || bRepeat || MouseCaptureState != EMouseCaptureState::Captured) return false;
		ReleasePlayMouseCapture();
		return true;
	}

	auto DEditorEngine::HandleGameInputMouseDown(
		const std::shared_ptr<FGenericWindow>& Window,
		EMouseButton Button) -> bool
	{
		if (!IsPlayingInNewWindow() || Button != EMouseButton::Left
			|| MouseCaptureState == EMouseCaptureState::Captured) return false;
		return RequestPlayMouseCapture(Window);
	}

	auto DEditorEngine::WithPlaySessionObjects(const std::function<void(const FPlayToEditorObjectMap&)>& Visit) -> bool
	{
		if (bApplyingPlayChanges || (PlayState != EPlayState::Playing && PlayState != EPlayState::Paused)) return false;
		bApplyingPlayChanges = true;
		struct FApplyScope
		{
			DEditorEngine& Engine;
			~FApplyScope()
			{
				Engine.bApplyingPlayChanges = false;
				if (std::exchange(Engine.bStopAfterApply, false)) Engine.StopPlaySession();
			}
		} Scope{*this};
		FPlayToEditorObjectMap Counterparts;
		Counterparts.reserve(PlayToEditorObjects.size());
		for (const auto& [PlayKey, EditorKey] : PlayToEditorObjects)
		{
			auto* PlayObject = ResolveObjectKey(PlayKey);
			auto* EditorObject = ResolveObjectKey(EditorKey);
			if (IsValid(PlayObject) && IsValid(EditorObject)) Counterparts.emplace(PlayObject, EditorObject);
		}
		Visit(Counterparts);
		return true;
	}

	auto DEditorEngine::GetNotificationManager() -> FNotificationManager&
	{
		auto* Service = GetEditorSubsystem<DEditorNotificationSubsystem>();
		require(Service);
		return Service->GetManager();
	}

}

namespace Durin
{
    auto DEditorEngine::GetEditorSubsystem(DClass* Type) const -> DEditorSubsystem*
    {
        if (!IsInGameThread() || !IsValid(Type) || !Type->IsChildOf(DEditorSubsystem::StaticClass())) return nullptr;
        return static_cast<DEditorSubsystem*>(EditorSubsystems.Find(Type));
    }
}
