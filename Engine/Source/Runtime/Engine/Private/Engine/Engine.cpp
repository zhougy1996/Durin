#include "Materials/Material.h"
#include "Engine/Engine.h"
#include "Threading/RunnableThread.h"

#include "GarbageCollectionScheduler.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/AssetManager.h"
#include "Engine/ProjectGameSettings.h"
#include "Asset/Load.h"
#include "Engine/MapChangeHandler.h"
#include "Client/SceneViewportRendering.h"

#include "Asset/CookedMeshLoadManager.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "CoreGlobals.h"

#include "Actors/CameraActor.h"
#include "Actors/PlayerController.h"
#include "Components/CameraComponent.h"
#include "SceneViewProjection.h"
#include "Client/ViewportClient.h"
#include "DObject/DObjectGlobals.h"
#include "IRendererModule.h"
#include "SceneViewExtension.h"
#include "Client/SceneViewport.h"
#include "Modules/ModuleManager.h"
#include "Interfaces/IProjectManager.h"
#include "Components/PrimitiveComponent.h"
#include "Profiling/Profiling.h"
#include "Application/MonaApplication.h"
#include "Application/MonaEventHandler.h"
#include "Asset/Asset.h"
#include "Window/GenericWindow.h"

#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
#if DURIN_WITH_EDITOR
		void DrawPlayCellBounds(const DWorld& World, FSceneViewInitOptions& View)
		{
			const auto* Partition = World.GetWorldPartition();
			if (World.GetWorldType() != EWorldType::PIE || !Partition || !Partition->bShowPlayCellBounds)
				return;
			FViewPrimitiveDrawInterface Draw(View);
			for (const auto& Entry : World.GetStreamingLevels())
			{
				const auto* Cell = Cast<DWorldPartitionCell>(Entry.Get());
				if (!Cell || !Cell->PlayGridCoordinate) continue;
				const auto [X, Y] = *Cell->PlayGridCoordinate;
				const double Size = Partition->CellSize;
				const FVector2 Min = Partition->GridOrigin + FVector2(X, Y) * Size;
				const FVector2 Max = Min + Size;
				const FVector2 Eye(View.ViewLocation);
				if (glm::distance(Eye, glm::clamp(Eye, Min, Max)) > View.ViewRenderDistance) continue;

				using EState = DLevelStreaming::ECurrentState;
				FVector4f Color{1.f};
				FSimpleElementLineStyle Style{.WidthPixels = 2.f};
				switch (Cell->GetCurrentState())
				{
				case EState::Unloaded: Color = {.55f, .55f, .55f, 1.f}; Style.Pattern = ESimpleElementLinePattern::Dashed; break;
				case EState::Loading: Color = {1.f, .55f, .04f, 1.f}; break;
				case EState::LoadedNotVisible: Color = {.05f, .65f, 1.f, 1.f}; break;
				case EState::MakingVisible: Color = {1.f, .95f, .05f, 1.f}; break;
				case EState::LoadedVisible: Color = {.1f, 1.f, .2f, 1.f}; break;
				case EState::MakingInvisible: Color = {.75f, .25f, 1.f, 1.f}; break;
				case EState::FailedToLoad: Color = {1.f, .05f, .05f, 1.f}; break;
				}
				// Leave both outlines readable where differently colored cells touch.
				const double Inset = Size * .005;
				const std::array<FVector3, 4> Corners{{
					{Min.x + Inset, Min.y + Inset, .05}, {Max.x - Inset, Min.y + Inset, .05},
					{Max.x - Inset, Max.y - Inset, .05}, {Min.x + Inset, Max.y - Inset, .05}}};
				for (size_t I = 0; I < Corners.size(); ++I)
					Draw.DrawLine(Corners[I], Corners[(I + 1) % Corners.size()], Color,
						ESceneDepthPriorityGroup::Foreground, Style);
			}
		}
#endif

		auto SetCameraViewOptions(const DCameraComponent& Camera, uint32 Width, uint32 Height, FSceneViewInitOptions& Options) -> void
		{
			const float AspectRatio = Camera.ResolveAspectRatio(Height ? static_cast<float>(Width) / Height : 1.0f);
			if (Camera.GetAspectRatioMode() != ECameraAspectRatioMode::Viewport)
				Options.AspectRatioConstraint = AspectRatio;
			Options.ViewLocation = Camera.GetWorldLocation();
			Options.ViewMatrix = Camera.GetViewMatrix();
			Options.ProjectionMatrix = Camera.GetProjectionMatrix(AspectRatio);
			Options.NearClipDistance = Camera.GetNearClip();
			Options.FarClipDistance = Camera.GetFarClip();
			Options.CameraPostProcessSettings = &Camera.PostProcessSettings;
			Options.CameraPostProcessBlendWeight = Camera.PostProcessBlendWeight;
			const auto& Distance = Camera.GetViewDistance();
			SceneViewProjection::ClampViewDistances(Options.FarClipDistance, Distance.FadeStart, Distance.RenderDistance,
				Options.ViewFadeStart, Options.ViewRenderDistance);
		}
	} // namespace

	class FEngineInputEventHandler final : public Mona::FMonaEventHandler
	{
	public:
		auto IsTarget(const std::shared_ptr<FGenericWindow>& Window) const -> bool
		{
			return GEngine && GEngine->GameInputWindow.lock() == Window;
		}
		auto OnWindowFocused(const std::shared_ptr<FGenericWindow>& Window, bool bFocused) -> void override
		{
			if (!IsTarget(Window)) return;
			GEngine->HandleGameInputWindowFocus(Window, bFocused);
			GEngine->GameInputState.SetFocused(bFocused);
			if (!bFocused && GEngine->MainWorld)
				if (auto* Controller = GEngine->MainWorld->GetLocalPlayerController()) Controller->CancelPlayerInput();
		}
		auto OnWindowCloseRequested(const std::shared_ptr<FGenericWindow>& Window) -> bool override
		{
			if (!IsTarget(Window)) return false;
			GEngine->HandleGameInputWindowClose(Window);
			return false;
		}
		auto OnKeyDown(const std::shared_ptr<FGenericWindow>& Window, EKey Key, EKeyModFlags, bool bRepeat) -> bool override
		{
			if (!IsTarget(Window)) return false;
			if (GEngine->HandleGameInputKeyDown(Window, Key, bRepeat)) return true;
			GEngine->GameInputState.SetKey(Key, true, bRepeat);
			return GEngine->GameInputState.IsEnabled();
		}
		auto OnKeyUp(const std::shared_ptr<FGenericWindow>& Window, EKey Key, EKeyModFlags) -> bool override
		{
			if (!IsTarget(Window)) return false;
			GEngine->GameInputState.SetKey(Key, false);
			return GEngine->GameInputState.IsEnabled();
		}
		auto OnMouseMove(const std::shared_ptr<FGenericWindow>& Window, FVector2d Position) -> bool override
		{
			if (!IsTarget(Window)) return false;
			GEngine->GameInputState.SetMousePosition(Position);
			return GEngine->GameInputState.IsEnabled();
		}
		auto OnMouseDown(const std::shared_ptr<FGenericWindow>& Window, EMouseButton Button, FVector2d Position) -> bool override
		{
			if (!IsTarget(Window)) return false;
			if (GEngine->HandleGameInputMouseDown(Window, Button)) return true;
			GEngine->GameInputState.SetMousePosition(Position);
			GEngine->GameInputState.SetMouseButton(Button, true);
			return GEngine->GameInputState.IsEnabled();
		}
		auto OnMouseUp(const std::shared_ptr<FGenericWindow>& Window, EMouseButton Button, FVector2d Position) -> bool override
		{
			if (!IsTarget(Window)) return false;
			GEngine->GameInputState.SetMousePosition(Position);
			GEngine->GameInputState.SetMouseButton(Button, false);
			return GEngine->GameInputState.IsEnabled();
		}
		auto OnMouseWheel(const std::shared_ptr<FGenericWindow>& Window, double, double DeltaY) -> bool override
		{
			if (!IsTarget(Window)) return false;
			GEngine->GameInputState.AddMouseWheel(DeltaY);
			return GEngine->GameInputState.IsEnabled();
		}
	};

	DEngine::DEngine(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer), EngineSubsystems(*this)
	{
	}

	DEngine::~DEngine() = default;

	auto DEngine::BeginTransaction(std::string_view, std::string_view, DObject*) -> int32 { return -1; }
	auto DEngine::EndTransaction() -> int32 { return 0; }
	auto DEngine::CancelTransaction(int32) -> void {}

	auto DEngine::InitializeEngineSubsystems() -> void
	{
		requiref(!bShutdownComplete, "Engine subsystem initialization is one-shot.");

		if (!bShutdownRequested) EngineSubsystems.Initialize();
	}

	auto DEngine::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Super::AddReferencedObjects(Collector);
		EngineSubsystems.AddReferencedObjects(Collector);
		DObject* Manager = AssetManager.Get();
		Collector.AddReferencedObject(Manager);
		if (Manager != AssetManager.Get()) AssetManager = Cast<DAssetManager>(Manager);
	}

	auto DEngine::Init(const FEngineInitContext&) -> bool
	{
		if (bShutdownRequested) return false;
		check(!RendererModule);

		if (!FModuleManager::Get().LoadModule("Engine"))
		{
			DURIN_ERROR("Engine subsystem providers could not start.");
			return false;
		}
		if (!InitializeCookedMeshLoadManager())
		{
			DURIN_ERROR("Cooked mesh load manager could not start.");
			return false;
		}
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::RendererBegin);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Startup.RendererInitialization");
			RendererModule = &FModuleManager::LoadModuleChecked<IRendererModule>("Renderer");
			if (MainSceneViewport)
				MainSceneViewport->InitializeViewState(RendererModule);
			for (const std::shared_ptr<FSceneViewport>& Viewport : AuxiliarySceneViewports)
				if (Viewport)
					Viewport->InitializeViewState(RendererModule);
		}
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::RendererReady);
		if (bShutdownRequested) return false;
		Mona::FMonaApplication::Get().SetGameEventHandler(std::make_unique<FEngineInputEventHandler>());
		return true;
	}

	auto DEngine::InitializeProject() -> std::expected<void, std::string>
	{
		auto& Projects = IProjectManager::Get();
		const auto IsStopping = [this] { return bShutdownRequested || IsEngineExitRequested(); };
		// Providers usually loaded this module as a project root.
		const FName NativeModule = GetGameSettings().NativeModule;
		if (Projects.AreProjectModulesAvailable() && !NativeModule.IsNone())
		{
			auto& Modules = FModuleManager::Get();
			if (!Modules.IsModuleLoaded(NativeModule) && !Modules.LoadModule(NativeModule))
				return std::unexpected(std::format("Could not load native gameplay module '{}' from Configs/Project.yaml:Game.NativeModule.",
					NativeModule.ToString()));
			if (IsStopping()) return std::unexpected("Engine stopped during native gameplay startup.");

			// Only a standalone game without a map has no possible GameMode override.
			const auto& Map = GetGameMapsSettings().GameDefaultMap;
			if (GetInitialWorldType() == EWorldType::Game && Map && !Map->IsValid())
			{
				if (const auto Mode = ResolveNativeGameMode(GetGameSettings()); !Mode)
					return std::unexpected(Mode.Result.Message);
			}
		}

		if (!Projects.LoadModulesForProject(ELoadingPhase::EngineReady, IsStopping))
			return std::unexpected(Projects.GetLastError());
		if (IsStopping()) return std::unexpected("Engine stopped during project module startup.");

		// A missing required provider leaves the editor shell usable without project content.
		if (!Projects.AreProjectModulesAvailable())
		{
			if (GetInitialWorldType() == EWorldType::Editor) return {};
			return std::unexpected("Required project modules are unavailable.");
		}

		if (GetAssetRuntimeConfiguration().IsAuthored())
		{
			Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::RegistryScanBegin);
			const auto Refresh = RefreshAssetRegistry(EAssetRegistryScanMode::Incremental);
			Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::RegistryScanComplete);
			if (!Refresh)
			{
				std::string Error = "Initial project asset catalog could not be admitted.";
				for (const auto& Cause : Refresh.Errors) Error += "\n" + FormatAssetRegistryError(Cause);
				return std::unexpected(std::move(Error));
			}
		}
		const auto& Management = GetAssetManagerSettings();
		if (!Management) return std::unexpected(Management.error());
		const auto ManagerClass = Management->ResolveManagerClass();
		if (!ManagerClass) return std::unexpected(ManagerClass.error());
		AssetManager = Cast<DAssetManager>(NewObject(*ManagerClass, this, FName("AssetManager")));
		if (const auto Initialized = AssetManager->StartInitialLoading(*Management); !Initialized)
			return std::unexpected(Initialized.error());
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::DefaultMaterialBegin);
		if (!DMaterial::InitDefaultMaterials())
			return std::unexpected("A complete Engine default surface material is required before world initialization.");
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::DefaultMaterialReady);
		// Project modules may add providers after the minimal shell's services.
		// The first World must capture the complete admitted provider set.
		InitializeEngineSubsystems();
		if (bShutdownRequested) return std::unexpected("Engine retired during service initialization.");
		return {};
	}

	auto DEngine::BeginDestroy() -> void
	{
		PreExit();
		ClearGameInputWindow();
		AuxiliarySceneViewports.clear();
		MainSceneViewport.reset();
		SetWorld(nullptr);
		DMaterial::ShutdownDefaultMaterials();
		if (GRenderingThread)
		{
			DestroyFence = std::make_unique<FRenderCommandFence>();
			DestroyFence->BeginFence();
		}
		Super::BeginDestroy();
	}

	auto DEngine::IsReadyForFinishDestroy() -> bool
	{
		return Super::IsReadyForFinishDestroy()
			   && (!DestroyFence || DestroyFence->IsFenceComplete());
	}

	auto DEngine::FinishDestroy() -> void
	{
		check(!DestroyFence || DestroyFence->IsFenceComplete());
		DestroyFence.reset();
		RendererModule = nullptr;
		Super::FinishDestroy();
	}

	auto DEngine::GetStartupError() const -> const std::string&
	{
		static const std::string Empty;
		return Empty;
	}

	auto DEngine::Tick(float DeltaSeconds, bool bIdleMode) -> void
	{
		if (bShutdownRequested || !std::isfinite(DeltaSeconds) || DeltaSeconds < 0.0f) return;

		(void)bIdleMode;
		PumpCookedMeshLoadManager();
		DPrimitiveComponent::ProcessPSOPrecacheRequests();
		if (GameInputWindow.expired() && GameInputState.IsEnabled()) ClearGameInputWindow();
		if (const auto Window = GameInputWindow.lock(); Window && Mona::FMonaApplication::IsInitialized())
		{
			const auto Capture = Mona::FMonaApplication::Get().GetInputCapture(Window);
			GameInputState.bKeyboardBlocked = Capture.bKeyboard;
			GameInputState.bMouseBlocked = Capture.bMouse;
			if (MainWorld)
				if (auto* Controller = MainWorld->GetLocalPlayerController())
					Controller->GetInputActions().SetDeviceBlocked(Capture.bKeyboard, Capture.bMouse);
		}
		// The destination is already current while its required levels are being prepared.
		if (auto* World = MainWorld.Get(); World && (!MapChange || MapChange->Phase == EMapChangePhase::Preflight))
		{
			World->Tick({.DeltaSeconds = DeltaSeconds, .GameInput = &GameInputState});
			if (World == MainWorld.Get()) World->UpdateLevelStreaming();
		}
		GameInputState.FinishGameTick();

	}

	auto DEngine::ForceGarbageCollection(bool bForcePurge) -> void
	{
		RequestGarbageCollection(bForcePurge);
	}

	auto DEngine::ConditionalCollectGarbage() -> void
	{
		Private::ConditionalCollectGarbage(LastGCFrame);
	}

	auto DEngine::AreHostConsumersIdle() -> bool
	{
		return !MapChange || !MapChange->bAdvancing;
	}

	auto DEngine::RequestSubsystemDeinitialization() -> void
	{
		CancelPendingMapChange();
		// Host retirement closes callback owners before another ordinary frame.
		if (MapChange) MapChange->OnComplete = {};
		const auto Contexts = WorldContexts;
		for (const auto& Context : Contexts) if (auto* World = Context.World()) World->BeginTearingDown();
	}

	auto DEngine::RequestShutdown() -> void
	{

		if (!std::exchange(bShutdownRequested, true)) RequestSubsystemDeinitialization();
	}

	auto DEngine::PreExit() -> void
	{
		if (bPreparingShutdown || bShutdownComplete) return;
		requiref(AreHostConsumersIdle() && !EngineSubsystems.IsPopulating(), "PreExit requires an idle host; callbacks must request shutdown.");
		bPreparingShutdown = true;
		struct FReset { bool& Flag; ~FReset() { Flag = false; } } Reset{bPreparingShutdown};
		if (GIsGameThreadIdInitialized) CheckGameThread();
		// Close external admission once; later calls only finish deferred teardown.
		RequestShutdown();
		MapChange.reset();
		ShutdownHostConsumers();
		// During GC the weak context may already be invalid. Cleanup removes the live context.
		if (MainWorld) ShutdownWorld(*MainWorld, EEndPlayReason::Quit);
		const auto Contexts = WorldContexts;
		for (const auto& Context : Contexts) if (auto* World = Context.World()) ShutdownWorld(*World, EEndPlayReason::Quit);
		if (AssetManager) AssetManager->Shutdown();
		EngineSubsystems.Deinitialize();
		if (MainSceneViewport) MainSceneViewport->ReleaseViewState();
		for (const auto& Viewport : AuxiliarySceneViewports) if (Viewport) Viewport->ReleaseViewState();
		bShutdownComplete = true;
	}

	auto DEngine::RedrawViewports() -> void
	{
		if (bShutdownRequested || GetStartupState() != EHostStartupState::Ready) return;
		auto SubmitViewport = [this](const std::shared_ptr<FSceneViewport>& Viewport, bool bMain) {
			if (!Viewport || !RendererModule) return;
			// A Game viewport has no scene while loading, or after a failed handoff.
			auto* Scene = Viewport->GetRenderScene();
			if (!Scene)
			{
				if (MapChange && MapChange->Phase != EMapChangePhase::Preflight) return;
				Scene = GetMainScene();
				if (!Scene) return;
			}
			const bool Window = Viewport->IsWindowBacked();
			if (Window && !bMain) return;
			if (!Window && !Viewport->ConsumeDisplayRequest()) return;
			Viewport->UpdateRHIViewport();
			const auto WindowTarget = Viewport->GetRHIViewport();
			const auto Texture = Viewport->GetRenderTargetRHI();
			if (Window ? !WindowTarget : !Texture) return;

			const auto Size = Viewport->GetDesiredSize();
			const uint32 Width = Window ? FMath::Max(8, FMath::CeilToInt(Size.x)) : Texture->GetSizeX();
			const uint32 Height = Window ? FMath::Max(8, FMath::CeilToInt(Size.y)) : Texture->GetSizeY();
			FSceneViewFamily Family;
			Family.Scene = Scene;
			if (!BuildViewportViews(Viewport.get(), Width, Height, bMain, Family)) return;
			Family.bPresentOutput = Window;
			if (bMain && !Window) Family.RenderTarget = Texture;
			BeginRenderingViewport(*RendererModule, Viewport, std::move(Family));
		};
		SubmitViewport(MainSceneViewport, true);
		for (const auto& Viewport : AuxiliarySceneViewports) SubmitViewport(Viewport, false);
	}

	auto DEngine::SetMainSceneViewport(std::shared_ptr<FSceneViewport> InSceneViewport) -> void
	{
		if (MainSceneViewport && MainSceneViewport != InSceneViewport
			&& !std::ranges::contains(AuxiliarySceneViewports, MainSceneViewport))
			MainSceneViewport->ReleaseViewState();
		MainSceneViewport = std::move(InSceneViewport);
		if (MainSceneViewport)
		{
			MainSceneViewport->InitializeViewState(RendererModule);
			MainSceneViewport->RequestHistoryReset();
			MainSceneViewport->UpdateRHIViewport();
		}
	}

	auto DEngine::RegisterAuxiliarySceneViewport(const std::shared_ptr<FSceneViewport>& InSceneViewport) -> void
	{
		if (InSceneViewport == nullptr || InSceneViewport->IsWindowBacked()) return;
		InSceneViewport->InitializeViewState(RendererModule);
		if (!std::ranges::contains(AuxiliarySceneViewports, InSceneViewport))
		{
			AuxiliarySceneViewports.push_back(InSceneViewport);
		}
	}

	auto DEngine::UnregisterAuxiliarySceneViewport(const FSceneViewport* InSceneViewport) -> void
	{
		std::erase_if(AuxiliarySceneViewports, [this, InSceneViewport](const std::shared_ptr<FSceneViewport>& Entry) {
			if (Entry.get() != InSceneViewport) return false;
			if (Entry && Entry != MainSceneViewport) Entry->ReleaseViewState();
			return true;
		});
	}

	auto DEngine::OpenLevel(FMapChangeRequest Request) -> bool
	{
		CheckGameThread();
		if (bShutdownRequested || MapChange || GetInitialWorldType() == EWorldType::Editor) return false;
		LastMapChangeProgress.reset();
		MapChange.reset(new FMapChangeHandler(*this, std::move(Request)));
		return true;
	}
	auto DEngine::OpenLevel(const FSoftObjectPath& Path) -> bool
	{
		return OpenLevel(FMapChangeRequest{.Path = Path, .bStartPlay = GetWorld() && GetWorld()->GetPlayState() != EWorldPlayState::Stopped});
	}
	auto DEngine::CancelPendingMapChange() -> void
	{
		CheckGameThread();
		if (MapChange) MapChange->Cancel();
	}
	auto DEngine::IsPreparingMapChange() const -> bool { return MapChange != nullptr; }
	auto DEngine::GetMapChangeProgress() const -> std::optional<FMapChangeProgress>
	{
		CheckGameThread();
		return MapChange ? MapChange->GetProgress() : LastMapChangeProgress;
	}
	// Only the ordinary frame advances and completes changes; UI callbacks request work.
	auto DEngine::TickMapChange() -> void
	{
		if (bShutdownRequested || !MapChange || MapChange->bAdvancing) return;

		MapChange->Tick();
		const auto Progress = MapChange->GetProgress();
		if (!IsMapChangeComplete(Progress.Phase)) return;
		auto OnComplete = std::move(MapChange->OnComplete);
		LastMapChangeProgress = Progress;
		MapChange.reset();
		if (OnComplete)
		{
			try { OnComplete(Progress); }
			catch (...) { DURIN_ERROR("Map change {} completion notification failed: {}", Progress.Id, FMapChangeHandler::DescribeException()); }
		}
	}
	auto DEngine::ShutdownWorld(DWorld& World, EEndPlayReason Reason) -> void
	{
		World.BeginTearingDown();
		World.FlushLevelStreamingForShutdown();
		World.EndPlay(Reason);
		World.CleanupWorld();
	}

	auto DEngine::ReleaseSceneWorld() -> void
	{
		TStrongObjectPtr<DWorld> Previous(MainWorld.Get());
		if (Previous)
		{
			ShutdownWorld(*Previous, EEndPlayReason::LevelTransition);
			SetWorld(nullptr);
		}
	}

	auto DEngine::PublishWorld(DWorld* World, uint64 Generation) -> void
	{
		CheckGameThread();
		check(World && !bShutdownRequested);
		requiref(BindWorld(*World, World->GetWorldType()), "Cannot adopt a foreign or retired World.");
		if (MainWorld.Get() != World) ReleaseSceneWorld();
		SceneGeneration = Generation;
		if (MainSceneViewport)
		{
			MainSceneViewport->SetSceneGeneration(Generation);
		}
		for (const auto& Viewport : AuxiliarySceneViewports) if (Viewport) Viewport->SetSceneGeneration(Generation);
		SetWorld(World);
	}
	auto DEngine::GetMainScene() const -> FSceneInterface*
	{
		return MainWorld ? MainWorld->GetRenderScene() : nullptr;
	}

	auto DEngine::SetWorld(DWorld* InWorld) -> bool
	{
		if (InWorld && !BindWorld(*InWorld, InWorld->GetWorldType())) return false;
		if (MainWorld.Get() == InWorld) return true;
		LastCameraViewSource = nullptr;
		bHasCameraViewSource = false;
		// PIE changes the default view without advancing the map generation.
		// In-flight draws keep the previous receipt, including their failure state.
		const auto ResetView = [bSwitching = MainWorld.Get() && InWorld](const auto& Viewport) {
			if (!Viewport || Viewport->GetRenderScene()) return;
			// Old map materials must be collectible even if this viewport never draws again.
			if (auto* State = Viewport->GetViewState()) State->ClearMIDPool();
			if (bSwitching) Viewport->SetSceneGeneration(Viewport->GetSceneGeneration());
			Viewport->RequestHistoryReset();
		};
		ResetView(MainSceneViewport);
		for (const auto& Viewport : AuxiliarySceneViewports) ResetView(Viewport);
		MainWorld = InWorld;
		return true;
	}

	auto DEngine::BindWorld(DWorld& World, EWorldType Type) -> bool
	{
		CheckGameThread();
		if (bShutdownRequested || !World.IsLive()) return false;
		if (auto* OuterHost = Cast<DEngine>(World.GetOuter()); OuterHost && OuterHost != this) return false;
		if (auto* Owner = World.HostEngine.Get(); Owner && Owner != this) return false;
		if (GetWorldContextFromWorld(&World)) return World.GetWorldType() == Type;

		auto& Context = WorldContexts.emplace_back();
		World.WorldType = Type;
		Context.WorldType = Type;
		Context.CurrentWorld = &World;
		World.HostEngine = this;
		return true;
	}

	auto DEngine::DestroyWorldContext(DWorld* World) -> void
	{
		CheckGameThread();
		std::erase_if(WorldContexts, [&](const auto& Context) { return !Context.World() || Context.World() == World; });
	}
	auto DEngine::GetWorldContextFromWorld(const DWorld* World) const -> const FWorldContext*
	{
		if (!World) return nullptr;
		for (const auto& Context : WorldContexts) if (Context.World() == World) return &Context;
		return nullptr;
	}

	auto DEngine::SetGameInputEnabled(bool bEnabled) -> void
	{
		GameInputState.SetEnabled(bEnabled && !GameInputWindow.expired());
		if (!GameInputState.IsEnabled() && MainWorld)
			if (auto* Controller = MainWorld->GetLocalPlayerController()) Controller->CancelPlayerInput();
	}

	auto DEngine::SetGameInputWindow(const std::shared_ptr<FGenericWindow>& InWindow) -> void
	{
		if (GameInputWindow.lock() == InWindow && (InWindow || !GameInputState.IsEnabled())) return;
		SetGameInputEnabled(false);
		GameInputState.bKeyboardBlocked = GameInputState.bMouseBlocked = false;
		GameInputState.SetFocused(false);
		GameInputWindow = InWindow;
		if (InWindow) GameInputState.SetFocused(InWindow->IsFocused());
	}

	auto DEngine::ClearGameInputWindow() -> void
	{
		SetGameInputWindow(nullptr);
	}

	auto DEngine::ResetGameInputMouse() -> void
	{
		GameInputState.ResetMouseTracking();
	}

	static auto GetWorldCamera(const DWorld* World) -> DCameraComponent*
	{
		if (World)
		{
			if (auto* Controller = World->GetLocalPlayerController(); Controller && World->ContainsActor(Controller))
				if (auto* Camera = Controller->GetViewTarget()->FindComponentByClass<DCameraComponent>()) return Camera;
			for (const auto& Level : World->GetLevels())
				if (auto* Camera = Level->GetPrimaryCameraActor(); Camera && !Camera->IsBeingDestroyed() && !Camera->IsPendingKill())
					return Camera->GetCameraComponent();
		}
		return nullptr;
	}

	auto DEngine::GetActiveCameraComponent() const -> DCameraComponent* { return GetWorldCamera(MainWorld.Get()); }

	auto DEngine::BuildWorldSceneView(const DWorld& World, uint32 Width, uint32 Height) const -> FSceneView
	{
		FSceneViewFamily Family;
		FSceneViewInitOptions Options(Family);
		Options.PostProcessWorld = &World;
		if (const auto* Camera = GetWorldCamera(&World))
		{
			SetCameraViewOptions(*Camera, Width, Height, Options);
#if DURIN_WITH_EDITOR
			DrawPlayCellBounds(World, Options);
#endif
		}
		FSceneView View(std::move(Options));
		View.SetViewRectangle({0, 0, Width, Height});
		return View;
	}
	auto DEngine::BuildMainSceneView(uint32 Width, uint32 Height) const -> FSceneView
	{
		FSceneView View;
		BuildSceneView(MainSceneViewport.get(), Width, Height, true, View);
		return View;
	}

	auto DEngine::BuildSceneView(const FSceneViewport* SceneViewport, uint32 Width, uint32 Height, bool bAllowCameraFallback, FSceneView& OutView) const -> bool
	{
		FSceneViewFamily Family;
		if (!BuildViewportViews(SceneViewport, Width, Height, bAllowCameraFallback, Family)) return false;
		if (SceneViewport) FSceneViewExtensions::SetupViewExtensions(Family, SceneViewport);
		OutView = std::move(Family.GetViews().front());
		OutView.SetViewRectangle(OutView.UnconstrainedViewRect == FSceneViewRect{}
			? FSceneViewRect{0, 0, Width, Height} : OutView.UnconstrainedViewRect);
		return true;
	}

	auto DEngine::BuildViewportViews(const FSceneViewport* SceneViewport, uint32 Width, uint32 Height,
		bool bAllowCameraFallback, FSceneViewFamily& Family) const -> bool
	{
		const auto* Client = SceneViewport ? SceneViewport->GetViewportClient() : nullptr;
		if (Client && Client->CalcSceneViewFamily(Width, Height, SceneViewport, Family)) return !Family.GetViews().empty();
		if (!bAllowCameraFallback) return false;

		FSceneViewInitOptions OutView(Family);
		OutView.PostProcessWorld = GetWorld();
		if (SceneViewport)
		{
			OutView.State = SceneViewport->GetViewState();
			OutView.bDiscardHistory = SceneViewport->ConsumeHistoryReset();
		}
		if (Client) OutView.Settings = Client->GetViewSettings();
		if (const DCameraComponent* CameraComponent = GetActiveCameraComponent())
		{
			if (!bHasCameraViewSource || LastCameraViewSource != CameraComponent)
			{
				OutView.bDiscardHistory = true;
				LastCameraViewSource = CameraComponent;
				bHasCameraViewSource = true;
			}
			SetCameraViewOptions(*CameraComponent, Width, Height, OutView);
#if DURIN_WITH_EDITOR
			if (const auto* World = GetWorld()) DrawPlayCellBounds(*World, OutView);
#endif
		}
		else if (bHasCameraViewSource && LastCameraViewSource != nullptr)
		{
			OutView.bDiscardHistory = true;
			LastCameraViewSource = nullptr;
		}
		AddSceneView(std::move(OutView));
		return true;
	}

	DEngine* GEngine = nullptr;
} // namespace Durin
