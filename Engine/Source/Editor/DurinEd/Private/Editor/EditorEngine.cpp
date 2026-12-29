#include "FileHelpers.h"
#include "TickableEditorObject.h"
#include "Templates/GuardValue.h"
#include "Asset/Load.h"
#include "AssetRegistry/Catalog.h"
#include "Misc/FileHelper.h"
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
#include "Editor/GlobalPlayWorldActions.h"
#include "WorldPartition/WorldPartitionCook.h"
#include "Engine/GameMapsSettings.h"
#include "Tools/EditorToolSubsystem.h"
#include "Notifications/Notification.h"
#include "Notifications/EditorNotificationSubsystem.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"
#include "EditorSupportDelegates.h"
#include "Thumbnail/ThumbnailManager.h"

#include "Asset/Mutation.h"
#include "Asset/Asset.h"
#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Actors/CameraActor.h"
#include "Actors/PlayerController.h"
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
#include "Framework/Application/SlateApplication.h"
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

		auto FindReusableMap(const FSoftObjectPath& Path) -> DWorld*
		{
			auto* Package = FindResidentPackage(Path.GetPackagePath());
			if (!Package || Package->IsNewlyCreated() || Package->IsDirty() || !Package->IsFullyLoaded()) return nullptr;
			auto* World = Cast<DWorld>(Package->FindTopLevelAsset(FName(Path.GetAssetPath().GetAssetName())));
			if (!IsValid(World) || World->HasEverBeenInitialized() || World->IsShutdownRequested()) return nullptr;
			auto* Level = World->GetPersistentLevel();
			if (!IsValid(Level) || Level->GetOuter() != World || Level->GetWorld()) return nullptr;
			const auto Entry = FindPackageExact(Path.GetPackagePath());
			if (!Entry) return nullptr;
			const auto Digest = FFileHelper::HashFileXx128(Entry->PhysicalPath);
			return Digest && *Digest == Package->GetDiskImageDigest() ? World : nullptr;
		}

		auto CollectMapPackagesForLoad(const DPackage* CurrentLevelPackage) -> std::vector<TWeakObjectPtr<DPackage>>
		{
			std::vector<TWeakObjectPtr<DPackage>> Packages;
			for (auto* Package : GDObjectArray.GetObjectsOfClass<DPackage>(EObjectQueryScope::LiveOnly))
				if (Package->IsAssetPackage()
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
		Trans->OnTransactionStateChanged().AddLambda([](const auto&, ETransactionStateEventType State) {
			if (State == ETransactionStateEventType::PostTransactionFinalized
				|| State == ETransactionStateEventType::UndoRedoFinalized
				|| State == ETransactionStateEventType::TransactionCanceled)
				FEditorSupportDelegates::RedrawAllViewports.Broadcast();
		});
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
		return !bLoadingEditorMap && !IsPlaying() && !bPlayHistoryCleanupPending
			&& (!EditorWorld || (!EditorWorld->IsShutdownRequested() && EditorWorld->GetPlayState() == EWorldPlayState::Stopped));
	}

	auto DEditorEngine::CanTransact() const -> bool
	{ return GEditor == this && GetCapabilities().bRunTools && Trans && Trans->CanTransact(); }
	auto DEditorEngine::CancelTransaction(int32 StartIndex) -> void { if (Trans) Trans->Cancel(StartIndex); }

	auto DEditorEngine::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Collector.RequestFinalReferenceScan();
		Super::AddReferencedObjects(Collector);
		EditorSubsystems.AddReferencedObjects(Collector);
		for (auto& Retired : RetiredPlayWorlds) Collector.AddReferencedObject(Retired.World);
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
		if (GEditor != this || !IsValid(this))
		{
			DURIN_ERROR("Editor initialization requires the active editor.");
			return false;
		}
		if (!Super::Init(Context)) return false;

		StartupState = EHostStartupState::Pending;
		StartupError = Context.ProjectAdmissionError;

		MainFrameModule = &FModuleManager::LoadModuleChecked<IMainFrameModule>("MainFrame");
		FModuleManager::Get().LoadModuleChecked("DurinMCP");
		InitializeEditorSubsystems();
		if (bShutdownRequested) return false;

		Profiling::SetStartupProjectMode(HasCurrentProject());
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::EditorShellBegin);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Startup.EditorShell");
			if (!MainFrameModule->CreateDefaultMainFrame(*this, Context.StartupWindow) || bShutdownRequested) return false;
			StartupWindow = Context.StartupWindow;
		}
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::EditorShellComplete);

		RegisterPlayCommands();
		return true;
	}

	auto DEditorEngine::Start() -> bool
	{
		CheckGameThread();
		const bool bWorkspaceReady = InitializeProjectWorkspace();
		if (bShutdownRequested) return false;

		// Keep the interactive shell available for project and workspace errors.
		StartupState = bWorkspaceReady ? EHostStartupState::Ready : EHostStartupState::Failed;
		if (bWorkspaceReady)
		{
			Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::HostReady);
			if (HasCurrentProject())
			{
				LoadDefaultMapAtStartup();
				if (bShutdownRequested) return false;
				// Restored editors may transact and focus native hosts. Finish map startup first.
				auto* Editors = GetEditorSubsystem<DAssetEditorSubsystem>();
				if (Editors && !Editors->RestorePreviouslyOpenAssets() && !bShutdownRequested)
					GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Some asset editors could not be restored."});
				if (bShutdownRequested) return false;
			}
		}
		Profiling::TryLogStartupTimingSummary();
		DURIN_DEBUG("Editor services initialized");
		return true;
	}

	auto DEditorEngine::RegisterPlayCommands() -> void
	{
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
	}

	auto DEditorEngine::QueryAutomationStartup(std::string& OutError) const -> EHostStartupState
	{
		OutError = StartupError;
		if (bShutdownRequested) return EHostStartupState::Pending;
		const auto State = GetStartupState();
		if (State != EHostStartupState::Ready) return State;
		if (!StartupError.empty()) return EHostStartupState::Failed;
		if (InitialLevelPath.IsValid())
		{
			if (!GetWorld() || GetWorld()->GetObjectPath() != InitialLevelPath.ToString())
			{
				OutError = "The initial level did not become active or was closed before presentation.";
				return EHostStartupState::Failed;
			}
		}
		if (GetWorld())
		{
			if (!MainSceneViewport) return EHostStartupState::Pending;
			const auto Presentation = MainSceneViewport->QueryPresentation(GetSceneGeneration());
			if (Presentation == EScenePresentationState::Failed)
			{
				OutError = "The committed initial scene could not render for primary presentation.";
				return EHostStartupState::Failed;
			}
			if (Presentation != EScenePresentationState::Presented) return EHostStartupState::Pending;
		}
		if (const auto Window = StartupWindow.lock())
		{
			const auto* Renderer = Mona::FSlateApplication::IsInitialized()
				? Mona::FSlateApplication::Get().GetRenderer() : nullptr;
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
		if (Previous) ShutdownWorld(*Previous, EEndPlayReason::LevelTransition);
		SetWorld(nullptr);
		EditorWorld = nullptr;
		EditedSublevelWorlds.clear();
		// Consume component removal commands before collecting the old object graph.
		FlushRenderingCommands();
		if (Previous && !Cast<DPackage>(Previous->GetOuter())) MarkObjectHierarchyAsGarbage(Previous);
	}

	auto DEditorEngine::RequestMapOpen(const FSoftObjectPath& Path, std::function<bool(uint64)> Validate,
		std::function<void(const FMapChangeProgress&)> Complete) -> uint64
	{
		CheckGameThread();
		if (!GetCapabilities().bEditWorld || IsPreparingMapChange() || !Validate || !Path.IsTopLevelAsset()) return 0;
		// A retired World may still be a resident asset. Resolve that identity
		// before the streamable request pins it, while keeping the source live.
		if (auto* Package = FindResidentPackage(Path.GetPackagePath()); Package && Package->IsFullyLoaded())
		{
			if (Package->IsNewlyCreated() || (EditorWorld && EditorWorld->GetPackage() == Package)) return 0;
			if (!FindReusableMap(Path))
			{
				const TGuardValue Operation(bLoadingEditorMap, true);
				const auto Collection = CollectPackageExports(std::array{TWeakObjectPtr<DPackage>(Package)});
				if (!Collection.Admission || !Collection.ReferencedPackages.empty()) return 0;
			}
		}
		return BeginMapChange({.Path = Path, .OnComplete = std::move(Complete)},
			[this, Path, Validate = std::move(Validate)](uint64 Id, DWorld& Candidate) -> std::expected<void, std::string> {
				if (!Validate(Id)) return std::unexpected("The document changed while opening the level.");
				return ReplaceEditorMap(Path, &Candidate);
			});
	}

	auto DEditorEngine::CancelMapOpen(uint64 Id) -> bool
	{
		const auto Progress = GetMapChangeProgress();
		if (!Progress || Progress->Id != Id || (Progress->Phase != EMapChangePhase::Preflight
			&& Progress->Phase != EMapChangePhase::LoadingAssets)) return false;
		CancelPendingMapChange();
		return true;
	}

	auto DEditorEngine::Map_Load(const FSoftObjectPath& Path) -> bool
	{
		const auto Result = ReplaceEditorMap(Path, nullptr);
		if (!Result) FFeedbackContext::Get().Error(Result.error());
		return Result.has_value();
	}

	auto DEditorEngine::ReplaceEditorMap(const FSoftObjectPath& Path, DWorld* Candidate) -> std::expected<void, std::string>
	{
		std::string Error;
		bool bReplacementStarted = false;
		bool bSucceeded = false;
		try { bSucceeded = LoadEditorMap(Path, Error, false, &bReplacementStarted, Candidate); }
		catch (const std::exception& Exception) { Error = Exception.what(); }
		catch (...) { Error = "Unknown map loading exception."; }
		if (bReplacementStarted && (!bSucceeded || !GetEditorWorld()) && !bShutdownRequested)
		{
			bSucceeded = false;
			try { if (!NewMap()) Error += " Could not create a blank map."; }
			catch (const std::exception& Exception) { Error += std::format(" Blank map creation failed: {}", Exception.what()); }
			catch (...) { Error += " Blank map creation failed."; }
		}
		if (!bSucceeded) return std::unexpected(Error.empty() ? "Map loading failed." : std::move(Error));
		return {};
	}

	auto DEditorEngine::MakeLevelCurrent(DLevelPlacement* Placement, std::string& Error) -> bool
	{
		CheckGameThread();
		Error.clear();
		auto* World = GetEditorWorld();
		if (!World || !GetCapabilities().bEditWorld || IsPlaying()
			|| bLoadingEditorMap || (Trans && (!Trans->CanTransact() || Trans->IsActive())))
		{ Error = "Finish the current edit before selecting a level."; return false; }
		TGuardValue Operation(bLoadingEditorMap, true);
		auto* Level = World->GetPersistentLevel();
		if (Placement)
		{
			if (!std::ranges::contains(World->GetLevelPlacements(), Placement, &TObjectPtr<DLevelPlacement>::Get))
			{ Error = "The placement is outside the editor map."; return false; }
			TStrongObjectPtr<DWorld> Source;
			try
			{
				Source.Reset(Placement->GetWorldAsset().LoadSynchronous());
				if (!Source || !World->MountEditorLevel(*Placement, *Source))
				{ Error = "Cannot edit this source map: " + Placement->GetWorldAsset().ToSoftObjectPath().ToString(); return false; }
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
		const auto* CurrentLevel = EditorWorld ? EditorWorld->GetPersistentLevel() : nullptr;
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
		bool* OutReplacementStarted, DWorld* Candidate) -> bool
	{
		CheckGameThread();
		Error.clear();
		if (bShutdownRequested || IsPlaying() || bLoadingEditorMap)
		{ Error = "Map loading requires an idle editor outside Play in Editor."; return false; }
		TGuardValue Operation(bLoadingEditorMap, true);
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
		TStrongObjectPtr<DWorld> World(Candidate);
		FUnpublishedEditorWorld Unpublished{nullptr};
		auto Initialize = [&] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Editor.InitializeMapWorld");
			Unpublished.World = World.Get();
			if (World->InitWorld({.Type = EWorldType::Editor, .Host = this, .Renderer = RendererModule})) return true;
			Error = "Map world initialization failed.";
			return false;
		};
		if (Candidate)
		{
			// A prepared document must never fall back to a blocking load after retirement.
			if (FindReusableMap(Resolved) != Candidate)
			{ Error = "The destination map is no longer reusable."; return false; }
			if (!Initialize()) return false;
		}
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
			const auto* CurrentLevel = EditorWorld ? EditorWorld->GetPersistentLevel() : nullptr;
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
			if (!Candidate && PreviousPackage != Resolved.GetPackagePath() && !std::ranges::contains(DepartingChildren, Resolved.GetPackagePath()))
			{
				World.Reset(FindReusableMap(Resolved));
			}
			if (World)
				std::erase_if(Packages, [&](const auto& Entry) { return Entry.Get() == World->GetPackage(); });
			const TWeakObjectPtr<DLevel> DestinationLevel(World ? World->GetPersistentLevel() : nullptr);
			EditorDestroyWorld();
			const auto Collection = CollectPackageExports(Packages);
			if (!Collection.Admission) { Error = Collection.Admission.error().ToString(); return false; }
			for (const auto& Referenced : Collection.ReferencedPackages)
				if (Referenced == Resolved.GetPackagePath() || Referenced == PreviousPackage || std::ranges::contains(DepartingChildren, Referenced))
					Error += Referenced.ToString() + " remains referenced.\n";
			if (!Error.empty()) return false;
			if (World && ((!Candidate && FindReusableMap(Resolved) != World.Get())
				|| DestinationLevel.Get() != World->GetPersistentLevel()))
			{ Error = "The destination map changed during world teardown."; return false; }
		}
		if (!Candidate)
		{
			// Only startup and explicit synchronous reload resolve an asset here.
			std::optional<UnifiedError::FError> LoadError;
			if (!World) World.Reset(LoadObject<DWorld>(Resolved, &LoadError));
			if (!World || !World->GetPersistentLevel())
			{ Error = LoadError ? LoadError->ToString() : "Map package contains no level."; return false; }
			if (!Initialize()) return false;
		}
		PublishWorld(World.Get(), GetSceneGeneration() + 1);
		Unpublished.World = nullptr;
		if (Profiling::AreStartupDiagnosticsEnabled())
			DURIN_DEBUG("Map published {} generation={} actors={}", Resolved.ToString(), GetSceneGeneration(),
				World->GetPersistentLevel()->GetActors().size());
		BroadcastMapChange(World.Get(), EMapChangeType::LoadMap);
		return true;
	}

	auto DEditorEngine::NewMap() -> DWorld*
	{
		CheckGameThread();
		if (bShutdownRequested || IsPlaying() || bLoadingEditorMap || !RendererModule) return nullptr;
		TGuardValue Operation(bLoadingEditorMap, true);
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
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>(this, {}));
		FUnpublishedEditorWorld Unpublished{World.Get()};
		if (!World->InitWorld({.Type = EWorldType::Editor, .Host = this, .Renderer = RendererModule})) return nullptr;
		PublishWorld(World.Get(), GetSceneGeneration() + 1);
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
		if (!EditorWorld) return true;
		auto* Package = Cast<DPackage>(EditorWorld->GetOuter());
		auto DepartingMaps = GetEditedSublevelPackages();
		if (Package && Package->IsAssetPackage()) DepartingMaps.emplace_back(Package);
		if (!DepartingMaps.empty())
		{
			if (const auto Admission = CheckPackageCollectionAllowed(); !Admission)
			{ Error = Admission.error().ToString(); return false; }
		}
		const TGuardValue Operation(bLoadingEditorMap, true);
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
		if (!World || bShutdownRequested || IsPlaying() || bLoadingEditorMap || World->IsShutdownRequested()
			|| (Trans && (!Trans->CanTransact() || Trans->IsActive())))
		{ Error = "Save As requires an idle current level."; return false; }
		const auto Destination = InspectAssetDestination(Path.GetView());
		std::error_code FilesystemError;
		if (!Destination || Destination.AssetExists() || FindPackage(Path.GetView()) || std::filesystem::exists(Destination.PhysicalPath, FilesystemError)
			|| FilesystemError)
		{ Error = "The destination level package is invalid or occupied."; return false; }

		const TGuardValue Operation(bLoadingEditorMap, true);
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

		FUnpublishedEditorWorld Unpublished{Saved.Get()};
		if (!Saved->InitWorld({.Type = EWorldType::Editor, .Host = this, .Renderer = RendererModule}))
		{ Error = "The saved map could not be activated."; return false; }
		if (!PrepareEditorWorldTeardown(Error)) return false;
		BroadcastMapChange(World, EMapChangeType::TearDownWorld);
		if (bShutdownRequested || IsPlaying() || World->IsShutdownRequested()
			|| (Trans && (!Trans->CanTransact() || Trans->IsActive())))
		{ Error = "The map was saved but could not be activated."; return false; }
		if (Trans) Trans->Reset("Save map as");
		PublishWorld(Saved.Get(), GetSceneGeneration() + 1);
		Unpublished.World = nullptr;
		BroadcastMapChange(Saved.Get(), EMapChangeType::SaveMapAs);
		return true;
	}

	auto DEditorEngine::PublishWorld(DWorld* World, uint64 Generation) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Editor.PublishWorld");
		check(!IsPlaying());
		Super::PublishWorld(World, Generation);
		EditorWorld = World;
	}

	auto DEditorEngine::Tick(float DeltaSeconds, bool bIdleMode) -> void
	{
		if (bShutdownRequested || !std::isfinite(DeltaSeconds) || DeltaSeconds < 0.0f) return;
		if (GetStartupState() == EHostStartupState::Failed)
		{
			if (MainFrameModule) MainFrameModule->TickMainFrame(DeltaSeconds);
			return;
		}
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
			const auto& Windows = Mona::FSlateApplication::Get().GetWindows();
			if (!std::ranges::contains(Windows, PlayWindow))
			{
				RequestStopPlaySession();
			}
		}
		bool bAWorldTicked = false;
		ELevelTick TickType = LEVELTICK_ViewportsOnly;
		// UI demand is known after Tick. Only an explicit editor view can still
		// consume this scene while default views follow the play World.
		if (EditorWorld && EditorWorld.Get() != GetWorld() && EditorWorld->GetRenderScene())
		{
			const auto DisplaysEditor = [Scene = EditorWorld->GetRenderScene()](const auto& Viewport) {
				return Viewport && Viewport->GetRenderScene() == Scene && Viewport->WasDisplayed();
			};
			if (DisplaysEditor(MainSceneViewport) || std::ranges::any_of(AuxiliarySceneViewports, DisplaysEditor))
			{
				EditorWorld->Tick({.DeltaSeconds = DeltaSeconds});
				bAWorldTicked = true;
			}
		}
		if (bShutdownRequested) return;
		if (auto* World = GetWorld())
		{
			bAWorldTicked = true;
			if (World->IsGameWorld())
				TickType = LEVELTICK_All;
		}
		DEngine::Tick(DeltaSeconds, bIdleMode);
		if (bPlayStopRequested && !bShutdownRequested && AreHostConsumersIdle())
			TeardownPlaySession();
		if (bShutdownRequested) return;
		if (bAWorldTicked) FTickableGameObject::TickObjects(nullptr, TickType, false, DeltaSeconds);
		if (bShutdownRequested) return;
		if (auto* AssetEditors = GetEditorSubsystem<DAssetEditorSubsystem>()) AssetEditors->HandleTicker(DeltaSeconds);
		if (bShutdownRequested) return;
		if (MainFrameModule) MainFrameModule->TickMainFrame(DeltaSeconds);
		if (bShutdownRequested) return;
		if (GEditor == this) GetDefaultThumbnailManager().TickSharedPool(GetCapabilities().bRunTools);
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
		// A provider may be removed before subsystem registration or after teardown.
		if (!EditorSubsystems.HasProvider(Provider)) return;
		CheckEditorSubsystemUpdate();

		EditorSubsystems.RemoveSubsystems(Provider);
	}

	auto DEditorEngine::RequestSubsystemDeinitialization() -> void
	{
		// Stop admitting packages before retiring prompts and notifications. Engine tracks submitted writes.
		PendingSaveAll.reset();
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
		if (EditorWorld) ShutdownWorld(*EditorWorld, EEndPlayReason::Quit);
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
		// Process exit can bypass the shell close prompt. Let the recording owner restore
		// its preview before shutdown blocks writes and cancels the remaining history.
		if (CanTransact() && Trans->IsActive())
		{
			if (auto* Editors = GetEditorSubsystem<DAssetEditorSubsystem>())
			{
				for (const auto& Toolkit : FToolkitManager::Get().GetToolkits(Editors))
				{
					if (!Trans->IsActive() || !CanTransact()) break;
					if (!Toolkit->IsClosed()) Toolkit->RequestDeactivate();
				}
			}
		}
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
		EditorWorld = nullptr;
		DEngine::BeginDestroy();
		// At shutdown there will be no later editor tick to retire queued play work.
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
		{
			auto Settings = SourceClient->GetViewSettings();
			Settings.bVisualizeBuffer = false;
			Settings.CurrentBufferVisualizationMode = {};
			PlayWindowViewportClient->SetViewSettings(Settings);
		}
	}

	auto DEditorEngine::StartPlaySession(DLevel* SourceLevel, std::string* OutError) -> bool
	{
		FPlayRequest Request;
		Request.SourceLevel = SourceLevel;
		return StartPlaySession(Request, OutError);
	}

	auto DEditorEngine::StartPlaySession(const FPlayRequest& Request, std::string* OutError) -> bool
	{
		return StartPlaySession(Request, OutError, nullptr);
	}

	auto DEditorEngine::StartPlaySession(const FPlayRequest& Request, std::string* OutError, const FPlayWorldBindings* Bindings) -> bool
	{
		if (!GetCapabilities().bRunTools) return false;

		DLevel* SourceLevel = Request.SourceLevel;
		if (OutError) OutError->clear();
		if (PlayState != EPlayState::Stopped)
		{
			if (OutError) *OutError = "A Play session is already active.";
			return false;
		}
		auto* Root = EditorWorld ? EditorWorld->GetPersistentLevel() : nullptr;
		if (!Root || EditorWorld->IsShutdownRequested()
			|| EditorWorld->GetPlayState() != EWorldPlayState::Stopped || !SourceLevel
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
		std::unordered_map<DObject*, DObject*> EditorToPlayObjects;
		DWorld* NewPlayWorld = nullptr;
		try { NewPlayWorld = FWorldPartitionCook::DuplicatePlayWorld(*EditorWorld, *PlayPackage, EditorToPlayObjects); }
		catch (const std::exception& Error)
		{
			if (OutError) *OutError = Error.what();
			MarkObjectHierarchyAsGarbage(PlayPackage);
			bPlayStopRequested = false;
			PlayState = EPlayState::Stopped;
			return false;
		}
		TStrongObjectPtr<DWorld> ConstructionGuard(NewPlayWorld);
		struct FInitializationCleanup
		{
			DEditorEngine& Editor;
			DWorld* World;
			~FInitializationCleanup()
			{
				if (!World) return;
				if (Editor.PlayWorld.Get() == World)
				{
					Editor.TeardownPlaySession();
					return;
				}
				World->CleanupWorld();
				Editor.bPlayStopRequested = false;
				Editor.PlayState = EPlayState::Stopped;
				Editor.RetirePlayWorld(World);
				Editor.bPlayHistoryCleanupPending = true;
				Editor.ReleaseRetiredPlaySessions();
			}
		} InitializationCleanup{*this, NewPlayWorld};
		const auto Mode = ResolveWorldGameMode(*NewPlayWorld, Request.GameMode);
		if (!Mode)
		{
			if (OutError) *OutError = Mode.Result.Message;
			return false;
		}

		try
		{
			if (!NewPlayWorld->InitWorld({.Type = EWorldType::PIE, .Host = this, .Renderer = RendererModule}))
			{
				if (OutError) *OutError = "Play World or scene initialization failed.";
				return false;
			}
			const auto Prepared = NewPlayWorld->PrepareStartupLevels();
			if (!Prepared || !*Prepared || bShutdownRequested)
			{
				if (OutError) *OutError = Prepared ? "PIE preparation interrupted." : Prepared.error();
				return false;
			}
		}
		catch (const std::exception& Error)
		{
			if (OutError) *OutError = Error.what();
			return false;
		}

		PlayWorld = NewPlayWorld;
		PlayDestination = Request.Destination;
		PlayToEditorObjects.clear();
		for (const auto& [EditorObject, PlayObject] : EditorToPlayObjects) PlayToEditorObjects.emplace_back(FObjectKey(PlayObject), FObjectKey(EditorObject));
		SetWorld(NewPlayWorld);
		NewPlayWorld->SetPhysicsSimulationEnabled(Request.bSimulatePhysics);
		AActor* ViewTargetOverride = nullptr;
		if (Request.StartLocation == EPlayStartLocation::EditorCamera)
		{
			ACameraActor* Camera = NewPlayWorld->SpawnActor<ACameraActor>("PIE_EditorCamera");
			if (!Camera || !Camera->GetCameraComponent())
			{
				if (OutError) *OutError = "Could not create the Play From Camera viewpoint.";
				return false;
			}
			Camera->GetCameraComponent()->SetLookAt(Request.CameraLocation, Request.CameraTarget);
			ViewTargetOverride = Camera;
		}

		GlobalPlayWorldActions = std::make_shared<FGlobalPlayWorldActions>(*this, Bindings);
		if (Request.Destination == EPlayDestination::NewWindow)
		{
			if (!Mona::FSlateApplication::IsInitialized() || !Mona::FSlateApplication::Get().GetRenderer())
			{
				if (OutError) *OutError = "Play window requires a UI renderer.";
				return false;
			}
			const auto EditorViewport = GetMainSceneViewport();
			InitializePlayWindowViewportClient(EditorViewport ? EditorViewport->GetViewportClient() : nullptr);
			PlayWindow = std::make_shared<MWindow>();
			PlayWindow->SetTitle("Durin Play");
			PlayWindow->ReshapeWindow({160.0f, 160.0f}, {1280.0f, 720.0f});
			auto& Application = Mona::FSlateApplication::Get();
			Application.AddWindow(PlayWindow, false);
			if (!Application.GetRenderer()->CreateViewport(PlayWindow))
			{
				if (OutError) *OutError = "Play viewport creation failed.";
				return false;
			}
			if (!Application.BindGameWindowInput(PlayWindow, std::shared_ptr<const FMonaUICommandList>(
				GlobalPlayWorldActions, &GlobalPlayWorldActions->Actions)))
			{
				if (OutError) *OutError = "Play window input registration failed.";
				return false;
			}
			Application.AddWindow(PlayWindow, true);
			PlayWindowViewport = FSceneViewport::CreateWindowBacked(
				PlayWindowViewportClient.get(), PlayWindow);
			PlayWindowViewport->SetSceneGeneration(GetSceneGeneration());
			PreviousSceneViewport = EditorViewport;
			SetMainSceneViewport(PlayWindowViewport);
			SetGameInputWindow(PlayWindow->GetNativeWindow());
		}

		if (!Trans->CanTransact() || Trans->IsActive())
		{
			if (OutError) *OutError = "Transaction history became unavailable while starting Play.";
			return false;
		}
		Trans->SetUndoBarrier();
		bPlayUndoBarrier = true;
		const auto Started = NewPlayWorld->TryStartPlay(Mode.GameModeClass);
		if (!Started)
		{
			if (OutError) *OutError = "PIE startup failed: " + Started.error();
			return false;
		}
		if (ViewTargetOverride && NewPlayWorld->ContainsActor(ViewTargetOverride))
		{
			if (auto* Player = NewPlayWorld->GetLocalPlayerController()) Player->SetViewTarget(ViewTargetOverride);
			else PreviewViewTarget = ViewTargetOverride;
		}
		InitializationCleanup.World = nullptr;
		PlayState = EPlayState::Playing;
		return true;
	}

	auto DEditorEngine::RequestStopPlaySession() -> void
	{
		CheckGameThread();
		if (IsPlaying() && PlayState != EPlayState::Stopping) bPlayStopRequested = true;
	}

	auto DEditorEngine::TeardownPlaySession() -> void
	{
		if (PlayState == EPlayState::Stopped) return;
		bPlayStopRequested = false;
		PlayState = EPlayState::Stopping;
		GlobalPlayWorldActions.reset();
		ReleasePlayMouseCapture();
		ClearGameInputWindow();
		DWorld* WorldToDestroy = PlayWorld.Get();
		if (WorldToDestroy) ShutdownWorld(*WorldToDestroy, EEndPlayReason::EndPlayInEditor);
		if (PlayDestination == EPlayDestination::NewWindow)
		{
			if (PlayWindowViewport && GetMainSceneViewport() == PlayWindowViewport)
				SetMainSceneViewport(PreviousSceneViewport.lock());
			if (PlayWindow)
			{
				const auto& Windows = Mona::FSlateApplication::Get().GetWindows();
				if (std::ranges::contains(Windows, PlayWindow)) Mona::FSlateApplication::Get().RequestDestroyWindow(PlayWindow);
			}
			PlayWindowViewport.reset();
			PlayWindowViewportClient.reset();
			PlayWindow.reset();
			PreviousSceneViewport.reset();
		}
		PlayWorld = nullptr;
		SetWorld(bShutdownRequested ? nullptr : EditorWorld.Get());
		PlayToEditorObjects.clear();
		if (WorldToDestroy) RetirePlayWorld(WorldToDestroy);
		bPlayHistoryCleanupPending = true;
		PlayDestination = EPlayDestination::EmbeddedViewport;
		ReleaseRetiredPlaySessions();
		PlayState = EPlayState::Stopped;
	}

	auto DEditorEngine::RetirePlayWorld(DWorld* World) -> void
	{
		auto& Fence = RetiredPlayWorlds.emplace_back(World, nullptr).Fence;
		if (GRenderingThread)
		{
			Fence = std::make_unique<FRenderCommandFence>();
			Fence->BeginFence();
		}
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
		std::erase_if(RetiredPlayWorlds, [bReleaseAll](const FRetiredPlayWorld& Retired) {
			if (Retired.Fence && !Retired.Fence->IsFenceComplete())
			{
				if (!bReleaseAll) return false;
				Retired.Fence->Wait();
			}
			if (auto* World = Retired.World)
				MarkObjectHierarchyAsGarbage(World->GetPackage() ? static_cast<DObject*>(World->GetPackage()) : World);
			return true;
		});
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

	auto DEditorEngine::SetEmbeddedInputTarget(const std::shared_ptr<FGenericWindow>& Window) -> bool
	{
		if (GameInputWindow.lock() == Window && Window) return true;
		ReleasePlayMouseCapture();
		ClearGameInputWindow();
		if (!Window) return false;
		if (Mona::FSlateApplication::IsInitialized() && (!GlobalPlayWorldActions ||
			!Mona::FSlateApplication::Get().BindEmbeddedInput(Window,
				std::shared_ptr<const FMonaUICommandList>(GlobalPlayWorldActions, &GlobalPlayWorldActions->Actions))))
			return false;
		SetGameInputWindow(Window);
		return true;
	}

	auto DEditorEngine::UpdateEmbeddedPlayMouseTarget(
		const std::shared_ptr<FGenericWindow>& Window,
		bool bFocused,
		bool bCaptureClicked) -> void
	{
		if (!IsPlaying() || IsPlayingInNewWindow()) return;
		if (!SetEmbeddedInputTarget(Window)) return;
		if (!bFocused || !Window->IsFocused())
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
		if (bPlayStopRequested) return false;
		if (IsPlayingInNewWindow() ? GameInputWindow.lock() != Window : !SetEmbeddedInputTarget(Window)) return false;
		if (IsPlayMouseCaptured()) return CapturedMouseWindow.lock() == Window;
		if (Mona::FSlateApplication::IsInitialized() && !Mona::FSlateApplication::Get().CaptureGameInput(Window)) return false;
		CapturedMouseWindow = Window;
		Window->SetCursorMode(ECursorMode::Captured);
		ResetGameInputMouse();
		SetGameInputEnabled(true);
		MouseCaptureState = EMouseCaptureState::Captured;
		return true;
	}

	auto DEditorEngine::ReleasePlayMouseCapture() -> void
	{
		const auto Window = CapturedMouseWindow.lock();
		CapturedMouseWindow.reset();
		MouseCaptureState = EMouseCaptureState::Released;
		if (Window && Mona::FSlateApplication::IsInitialized())
			Mona::FSlateApplication::Get().ReleaseGameInputCapture(Window);
		SetGameInputEnabled(false);
		if (Window) Window->SetCursorMode(ECursorMode::Free);
	}

	auto DEditorEngine::SuspendPlayMouseCapture() -> void
	{
		if (!IsPlayMouseCaptured()) return;
		ReleasePlayMouseCapture();
		MouseCaptureState = EMouseCaptureState::Suspended;
	}

	auto DEditorEngine::HandleGameInputWindowFocus(
		const std::shared_ptr<FGenericWindow>& Window,
		bool bFocused) -> void
	{
		if (GameInputWindow.lock() != Window) return;
		if (!bFocused) SuspendPlayMouseCapture();
		else if (MouseCaptureState == EMouseCaptureState::Suspended)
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
		if (bPlayStopRequested || bApplyingPlayChanges || (PlayState != EPlayState::Playing && PlayState != EPlayState::Paused)) return false;
		bApplyingPlayChanges = true;
		struct FApplyScope
		{
			DEditorEngine& Engine;
			~FApplyScope()
			{
				Engine.bApplyingPlayChanges = false;
			}
		} Scope{*this};
		FPlayToEditorObjectMap Counterparts;
		Counterparts.reserve(PlayToEditorObjects.size());
		for (const auto& [PlayKey, EditorKey] : PlayToEditorObjects)
		{
			auto* PlayObject = PlayKey.ResolveObjectPtr();
			auto* EditorObject = EditorKey.ResolveObjectPtr();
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
