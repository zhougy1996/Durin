#include "Misc/RuntimePaths.h"
#include "Engine/Engine.h"
#include "Threading/RunnableThread.h"

#include "GarbageCollectionScheduler.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/AssetManager.h"
#include "Project/Project.h"
#include "Engine/MapChangeHandler.h"
#include "Rendering/ViewportPresentation.h"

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
#include "Client/SceneViewport.h"
#include "Modules/ModuleManager.h"
#include "Materials/DefaultMaterialService.h"
#include "Components/PrimitiveComponent.h"
#include "Profiling/Profiling.h"
#include "Application/MonaApplication.h"
#include "Application/MonaEventHandler.h"
#include "Asset/Asset.h"
#include "Window/GenericWindow.h"

#include "DynamicRHI.h"
#include "Rendering/SceneInterface.h"
#include "RHICommandList.h"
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

		struct FViewportDrawObserver
		{
			std::shared_ptr<FSceneViewport> Viewport;
			bool bPublishStatistics;
			bool bCaptureGraph;
			uint64 Generation;
			std::shared_ptr<FViewportOutputReceipt> Receipt;

			void operator()(FSceneViewFamilyResult Result, bool bHasTarget = true) const
			{
				const bool Success = Result.Result == ERenderViewResult::Success;
				if (bPublishStatistics)
				{
					const bool bAvailable = Success && !Result.PerViewStatistics.empty();
					Viewport->PublishRenderStatistics_RenderThread(
						bAvailable ? Result.PerViewStatistics.front() : FSceneViewStatistics{}, bAvailable);
				}
				if (bCaptureGraph) Viewport->PublishRenderGraphCapture_RenderThread(
					Success ? std::move(Result.GraphCapture) : nullptr, Success);
				if (bHasTarget)
				{
					Viewport->PublishRenderOutcome_RenderThread(Generation, Result.Result);
					Receipt->RecordProduced(Success ? Generation : 0);
				}
			}
		};

		auto SetCameraViewOptions(const DCameraComponent& Camera, uint32 Width, uint32 Height, FSceneViewInitOptions& Options) -> void
		{
			const float AspectRatio = Camera.ResolveAspectRatio(Height ? static_cast<float>(Width) / Height : 1.0f);
			if (Camera.GetAspectRatioMode() != ECameraAspectRatioMode::Viewport)
				Options.AspectRatioConstraint = AspectRatio;
			Options.ViewLocation = Camera.GetWorldLocation();
			Options.ViewMatrix = Camera.GetViewMatrix();
			Options.ProjectionMatrix = Camera.GetProjectionMatrix(AspectRatio);
			Options.DepthConvention = ESceneDepthConvention::ReversedZ;
			Options.NearClipDistance = Camera.GetNearClip();
			Options.FarClipDistance = Camera.GetFarClip();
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

	DEngine::FWorldInitializationScope::FWorldInitializationScope(DEngine& InHost, DWorld& InWorld)
		: Host(InHost), World(InWorld)
	{
		Host.InitializingWorlds.push_back(&World);
		if (Host.bShutdownRequested) World.BeginTearingDown();
	}

	DEngine::FWorldInitializationScope::~FWorldInitializationScope()
	{
		std::erase(Host.InitializingWorlds, &World);
	}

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
		for (DWorld* World : InitializingWorlds)
		{
			DObject* Object = World;
			Collector.AddReferencedObject(Object);
		}
	}

	auto DEngine::Init(const FEngineInitContext& Context) -> bool
	{
		if (bInitStarted || bShutdownRequested)
		{
			DURIN_ERROR("Engine initialization is one-shot.");
			return false;
		}
		bInitStarted = true;

		bool bInitialized = InitInternal(Context);
		if (bShutdownRequested && bInitialized)
		{
			DURIN_ERROR("Engine retired during initialization.");
			bInitialized = false;
		}
		if (!bInitialized) RequestShutdown();
		return bInitialized;
	}

	auto DEngine::InitInternal(const FEngineInitContext&) -> bool
	{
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
			MainScene = RendererModule->CreateScene();
			if (MainSceneViewport)
				MainSceneViewport->InitializeViewState(RendererModule);
			for (const std::shared_ptr<FSceneViewport>& Viewport : AuxiliarySceneViewports)
				if (Viewport)
					Viewport->InitializeViewState(RendererModule);
		}
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::RendererReady);
		Mona::FMonaApplication::Get().SetGameEventHandler(std::make_unique<FEngineInputEventHandler>());
		return true;
	}

	auto DEngine::InitializeProjectContent() -> std::expected<void, std::string>
	{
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
		FAssetManagerSettings Management;
		if (const auto* Project = GetCurrentProject())
		{
			const auto Loaded = FProjectAssetManagerSettingsStore(RuntimePathBinding("ProjectConfig").empty() ? std::filesystem::path(Project->ProjectDir) / "Configs" / "Project.yaml" : std::filesystem::path(RuntimePathBinding("ProjectConfig"))).Load(Management);
			if (!Loaded) return std::unexpected(Loaded.error());
		}
		DClass* ManagerClass = Management.AssetManagerClass.empty() ? DAssetManager::StaticClass()
			: FindClassByQualifiedName(FName(Management.AssetManagerClass));
		if (!ManagerClass || !CanConstructObjectOfClass(ManagerClass, DAssetManager::StaticClass()))
			return std::unexpected("AssetManager.Class must name an exact registered DAssetManager subclass.");
		AssetManager = Cast<DAssetManager>(NewObject(ManagerClass, this, FName("AssetManager")));
		if (const auto Initialized = AssetManager->StartInitialLoading(std::move(Management)); !Initialized)
			return std::unexpected(Initialized.error());
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::DefaultMaterialBegin);
		// The service owns its explicit ErrorMaterial fallback policy.
		(void)InitializeDefaultMaterialService();
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::DefaultMaterialReady);
		// Project modules may add providers after the minimal shell's services.
		// The first World must capture the complete admitted provider set.
		InitializeEngineSubsystems();
		if (bShutdownRequested) return std::unexpected("Engine retired during service initialization.");
		auto* World = NewObject<DWorld>(this, "MainWorld");
		struct FUnpublishedWorld
		{
			DWorld* World;
			~FUnpublishedWorld() { if (World) { World->CleanupWorld(); MarkObjectHierarchyAsGarbage(World); } }
		} Unpublished{World};
		World->SetWorldType(GetInitialWorldType());
		World->SetRenderScene(MainScene.get());
		World->InitializeSubsystems();
		if (bShutdownRequested || World->IsShutdownRequested()) return std::unexpected("World retired during initialization.");
		SetWorld(World);
		Unpublished.World = nullptr;
		return {};
	}

	auto DEngine::BeginDestroy() -> void
	{
		PreExit();
		ClearGameInputWindow();
		MapChange.reset();
		if (MainWorld) MainWorld->CleanupWorld();
		AuxiliarySceneViewports.clear();
		MainSceneViewport.reset();
		SetWorld(nullptr);
		if (MainScene != nullptr)
		{
			MainScene->Release();
			MainScene.reset();
		}
		ShutdownDefaultMaterialService();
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
		if (MainWorld) MainWorld->Tick({.DeltaSeconds = DeltaSeconds, .GameInput = &GameInputState});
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
		for (const auto& Context : WorldContexts)
			if (auto* World = Context.World(); World && !World->IsReadyForFinishDestroy()) return false;
		return !MainWorld || MainWorld->IsReadyForFinishDestroy();
	}

	auto DEngine::RequestSubsystemDeinitialization() -> void
	{
		CancelPendingMapChange();
		// Host retirement closes callback owners before another ordinary frame.
		if (MapChange) MapChange->OnComplete = {};
		const auto Contexts = WorldContexts;
		for (const auto& Context : Contexts) if (auto* World = Context.World()) World->BeginTearingDown();
		for (DWorld* World : InitializingWorlds) World->BeginTearingDown();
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
		ShutdownHostConsumers();
		const auto Contexts = WorldContexts;
		for (const auto& Context : Contexts) if (auto* World = Context.World()) World->CleanupWorld();
		if (AssetManager) AssetManager->Shutdown();
		EngineSubsystems.Deinitialize();
		if (MainSceneViewport) MainSceneViewport->ReleaseViewState();
		for (const auto& Viewport : AuxiliarySceneViewports) if (Viewport) Viewport->ReleaseViewState();
		bShutdownComplete = true;
	}

	auto DEngine::RedrawViewports() -> void
	{
		if (bShutdownRequested || (GetStartupState() != EHostStartupState::Ready && !ShouldDrawStartupScene())) return;
		auto SubmitViewport = [this](const std::shared_ptr<FSceneViewport>& Viewport, bool bMain) {
			if (!Viewport || !RendererModule) return;
			const bool Window = Viewport->IsWindowBacked();
			if (Window && !bMain) return;
			if (!Window && !Viewport->ConsumeDisplayRequest()) return;
			Viewport->UpdateRHIViewport();
			const auto WindowTarget = Viewport->GetRHIViewport();
			const auto Texture = Viewport->GetRenderTargetRHI();
			if (Window ? !WindowTarget : !Texture) return;

			const auto Size = Viewport->GetDesiredSize();
			const uint32 Width = FMath::Max(8, FMath::CeilToInt(Size.x));
			const uint32 Height = FMath::Max(8, FMath::CeilToInt(Size.y));
			FSceneViewFamily Family;
			Family.Scene = Viewport->GetRenderScene() ? Viewport->GetRenderScene() : MainScene.get();
			const auto* Client = Viewport->GetViewportClient();
			if (!Client || !Client->CalcSceneViewFamily(Width, Height, Family))
			{
				FSceneViewInitOptions InitOptions(Family);
				if (!BuildSceneViewInitOptions(Viewport.get(), Width, Height, bMain, InitOptions)) return;
				AddSceneView(std::move(InitOptions));
			}
			if (Family.GetViews().empty()) return;
			const bool Reset = Viewport->ConsumeHistoryReset();
			for (auto& View : Family.GetViews())
			{
				View.bDiscardHistory |= Reset;
				FViewPrimitiveDrawInterface(View).Seal();
			}
			Family.bPresentOutput = Window;
			const bool bPublishStatistics = Viewport->ConsumePrimaryViewStatisticsRequest();
			if (bPublishStatistics && Family.StatisticsScope == EViewStatisticsScope::None)
				Family.StatisticsScope = EViewStatisticsScope::PrimaryView;
			Family.bCaptureGraph = Viewport->ConsumeRenderGraphCaptureRequest();
			FViewportDrawObserver Observer{Viewport, bPublishStatistics, Family.bCaptureGraph,
				Viewport->GetSceneGeneration(), Viewport->GetOutputReceipt()};
			if (bMain && !Window)
			{
				Family.RenderTarget = Texture;
				RendererModule->BeginRenderingViewFamily(std::move(Family), std::move(Observer));
				return;
			}

			FViewFamilyOutput Output;
			Family.GetViewPreparation = [Viewport, Count = Family.GetViews().size()](size_t Index, const FSceneView&) {
				return Viewport->GetViewPreparation_RenderThread(Index, Count);
			};
			Output.AcquireOutput = [WindowTarget, Texture, Window](FRHICommandListImmediate& Commands) -> FTextureRHIRef {
				if (!Window) return Texture;
				Commands.BeginDrawingViewport(WindowTarget, nullptr);
				return GDynamicRHI->RHIGetViewportBackBuffer(WindowTarget);
			};
			Output.FinishOutput = [WindowTarget, Window, Observer = std::move(Observer)](
				FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Result) {
				const auto Outcome = Result.Result;
				Observer(std::move(Result), Target != nullptr);
				if (!Window) return;
				if (!Target)
				{
					Commands.EndDrawingViewport(WindowTarget, false, false);
					return;
				}
				if (Outcome == ERenderViewResult::RendererResourcesPending)
				{
					FRHIRenderPassInfo Clear;
					Clear.RenderTargetLayout.NumColorRenderTargets = 1;
					auto& Attachment = Clear.RenderTargetLayout.ColorAttachments[0].RenderTarget;
					Attachment.Format = Target->GetFormat();
					Attachment.FinalLayout = ERHITextureLayout::Present;
					Attachment.FinalAccess = ERHIAccess::Present;
					Clear.ColorRenderTargets[0] = Target;
					Clear.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 1.f);
					Commands.BeginRenderPass(Clear, "PendingSceneWindow");
					Commands.EndRenderPass();
					Commands.EndDrawingViewport(WindowTarget, true, false);
					return;
				}
				EndDrawingViewportWithReceipts(Commands, WindowTarget, Outcome == ERenderViewResult::Success,
					{{Observer.Receipt, Observer.Generation}});
			};
			RendererModule->BeginRenderingViewFamily(std::move(Family), std::move(Output));
		};
		SubmitViewport(MainSceneViewport, true);
		for (const auto& Viewport : AuxiliarySceneViewports) SubmitViewport(Viewport, false);
	}

	auto DEngine::SetMainSceneViewport(std::shared_ptr<FSceneViewport> InSceneViewport) -> void
	{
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
		std::erase_if(AuxiliarySceneViewports, [InSceneViewport](const std::shared_ptr<FSceneViewport>& Entry) {
			return Entry.get() == InSceneViewport;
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
		return OpenLevel(FMapChangeRequest{.Path = Path});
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
		if (bShutdownRequested || !MapChange) return;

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
	auto DEngine::AdoptSceneWorld(DWorld* World, FScenePtr Scene, uint64 Generation) -> void
	{
		CheckGameThread();
		check(World && Scene && !bShutdownRequested);

		TStrongObjectPtr<DWorld> Previous(MainWorld.Get());
		if (Previous) Previous->SetRenderScene(nullptr);
		if (MainScene) { MainScene->Release(); MainScene.reset(); }
		MainScene = std::move(Scene);
		SceneGeneration = Generation;
		if (MainSceneViewport)
		{
			MainSceneViewport->SetSceneGeneration(Generation);
			if (MainSceneViewport->IsWindowBacked()) MainSceneViewport->RequestResourcePreparation();
		}
		for (const auto& Viewport : AuxiliarySceneViewports) if (Viewport) Viewport->SetSceneGeneration(Generation);
		SetWorld(World);
		if (Previous && Previous.Get() != World) Previous->CleanupWorld();
	}
	auto DEngine::SetWorld(DWorld* InWorld) -> void
	{
		if (InWorld) RegisterWorldContext(*InWorld);
		if (MainWorld.Get() == InWorld) return;
		LastCameraViewSource = nullptr;
		bHasCameraViewSource = false;
		if (MainSceneViewport)
			MainSceneViewport->RequestHistoryReset();
		for (const std::shared_ptr<FSceneViewport>& Viewport : AuxiliarySceneViewports)
			if (Viewport)
				Viewport->RequestHistoryReset();
		if (MainWorld) MainWorld->SetRenderScene(nullptr);
		MainWorld = InWorld;
		if (MainWorld) MainWorld->SetRenderScene(MainScene.get());
	}
	auto DEngine::RegisterWorldContext(DWorld& World) -> void
	{
		CheckGameThread();
		for (auto& Context : WorldContexts)
			if (Context.World() == &World) { Context.WorldType = World.GetWorldType(); return; }
		FWorldContext Context;
		Context.WorldType = World.GetWorldType(); Context.CurrentWorld = &World;
		WorldContexts.push_back(std::move(Context));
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
		if (World && World->GetCurrentLevel())
		{
			if (APlayerController* Controller = World->GetLocalPlayerController(); Controller
																					   && World->ContainsActor(Controller))
			{
				AActor* Target = Controller->GetViewTarget();
				if (Target
					&& !Target->IsPendingKill()
					&& !Target->IsBeingDestroyed()
					&& World->ContainsActor(Target))
				{
					if (DCameraComponent* Camera = Target->FindComponentByClass<DCameraComponent>()) return Camera;
				}
			}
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
		if (const auto* Camera = GetWorldCamera(&World))
		{
			SetCameraViewOptions(*Camera, Width, Height, Options);
#if DURIN_WITH_EDITOR
			DrawPlayCellBounds(World, Options);
#endif
		}
		FSceneView View(std::move(Options));
		View.SetViewRectangle({0, 0, Width, Height});
		FViewPrimitiveDrawInterface(View).Seal();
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
		FSceneViewInitOptions Options(Family);
		if (!BuildSceneViewInitOptions(SceneViewport, Width, Height, bAllowCameraFallback, Options)) return false;
		OutView = FSceneView(std::move(Options));
		FViewPrimitiveDrawInterface(OutView).Seal();
		if (SceneViewport) OutView.bDiscardHistory |= SceneViewport->ConsumeHistoryReset();
		OutView.SetViewRectangle(OutView.UnconstrainedViewRect == FSceneViewRect{}
			? FSceneViewRect{0, 0, Width, Height} : OutView.UnconstrainedViewRect);
		return true;
	}

	auto DEngine::BuildSceneViewInitOptions(const FSceneViewport* SceneViewport, uint32 Width, uint32 Height,
		bool bAllowCameraFallback, FSceneViewInitOptions& OutView) const -> bool
	{
		if (SceneViewport != nullptr)
		{
			OutView.ViewState = SceneViewport->GetViewStateId();
			if (const FViewportClient* ViewportClient = SceneViewport->GetViewportClient())
			{
				const bool bHasClientView = ViewportClient->CalcSceneViewInitOptions(Width, Height, OutView);
				OutView.Settings = ViewportClient->GetViewSettings();
				if (bHasClientView) return true;
			}
		}

		if (bAllowCameraFallback)
		{
			if (const DCameraComponent* CameraComponent = GetActiveCameraComponent())
			{
				if (!bHasCameraViewSource
					|| LastCameraViewSource != CameraComponent)
				{
					if (SceneViewport != nullptr)
						SceneViewport->RequestHistoryReset();
					LastCameraViewSource = CameraComponent;
					bHasCameraViewSource = true;
				}
				SetCameraViewOptions(*CameraComponent, Width, Height, OutView);
#if DURIN_WITH_EDITOR
				if (const auto* World = GetWorld()) DrawPlayCellBounds(*World, OutView);
#endif
				return true;
			}
		}
		// The primary viewport historically renders a default identity view when no
		// camera exists; auxiliary viewports instead stay dormant without a client view.
		if (bAllowCameraFallback && bHasCameraViewSource
			&& LastCameraViewSource != nullptr)
		{
			if (SceneViewport != nullptr)
				SceneViewport->RequestHistoryReset();
			LastCameraViewSource = nullptr;
		}
		return bAllowCameraFallback;
	}

	DEngine* GEngine = nullptr;
} // namespace Durin
