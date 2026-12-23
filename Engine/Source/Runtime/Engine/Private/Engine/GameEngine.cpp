#include "Tickable.h"
#include "Engine/GameEngine.h"

#include "Asset/Asset.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Components/MeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "StaticMesh/StaticMesh.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialInterface.h"
#include "CoreGlobals.h"
#include "Engine/Level.h"
#include "Engine/MapChange.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "Application/MonaApplication.h"
#include "Client/SceneViewport.h"
#include "Client/GameSurface.h"
#include "Logging/LogMacros.h"
#include "Rendering/MonaRenderer.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"

namespace Durin
{
	DGameEngine::DGameEngine(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto DGameEngine::Init(const FEngineInitContext& Context) -> bool
	{
		if (!Super::Init(Context)) return false;
		StartupState = EHostStartupState::Pending;
		const auto& GameWindow = Context.StartupWindow;
		if (!GameWindow || !GameWindow->GetNativeWindow())
			return FailStartup("Game initialization requires a native startup window.");
		auto& MonaApp = Mona::FMonaApplication::Get();
		if (!MonaApp.GetRenderer()->CreateViewport(GameWindow))
			return FailStartup("Game viewport creation failed.");
		MonaApp.AddWindow(GameWindow, true);
		SetMainSceneViewport(FSceneViewport::CreateWindowBacked(nullptr, GameWindow));
		SetGameInputWindow(GameWindow->GetNativeWindow());
#if !DURIN_BUILD_SHIPPING && defined(_WIN32)
		const auto* Mode = std::getenv("DURIN_MONA_GAME");
		if (Mode && std::string_view(Mode) == "1")
		{
			auto Surface = std::make_shared<FGameSurface>(*this);
			if (Surface->IsReady()) GameSurface = std::move(Surface);
			else DURIN_ERROR("Mona game overlay requires the cooked Mona.Surface program.");
		}
#endif
		return true;
	}

	auto DGameEngine::Tick(float DeltaSeconds, bool bIdleMode) -> void
	{
		if (bShutdownRequested || !std::isfinite(DeltaSeconds) || DeltaSeconds < 0.0f
			|| GetStartupState() != EHostStartupState::Ready) return;
		if (GameSurface) GameSurface->Update(DeltaSeconds);
		Super::Tick(DeltaSeconds, bIdleMode);
		if (!bShutdownRequested) FTickableGameObject::TickObjects(nullptr, LEVELTICK_All, false, DeltaSeconds);
	}

	auto DGameEngine::RequestSubsystemDeinitialization() -> void
	{
		ReleaseGameMouseCapture();
		if (GameSurface) GameSurface->Retire();
		GameSurface.reset();
		Super::RequestSubsystemDeinitialization();
	}

	auto DGameEngine::BeginDestroy() -> void
	{
		ReleaseGameMouseCapture();
		DEngine::BeginDestroy();
	}

	auto DGameEngine::RequestGameMouseCapture(const std::shared_ptr<FGenericWindow>& Window) -> bool
	{
		if (bShutdownRequested || IsEngineExitRequested() || !Window || !Window->IsFocused() || GetStartupState() != EHostStartupState::Ready) return false;
		if (GameSurface && GameSurface->IsModal()) return false;
		if (GameInputWindow.lock() != Window) SetGameInputWindow(Window);
		if (CapturedMouseWindow.lock() == Window) return true;
		ReleaseGameMouseCapture();
		CapturedMouseWindow = Window;
		Window->SetCursorMode(ECursorMode::Captured);
		ResetGameInputMouse();
		SetGameInputEnabled(true);
		return true;
	}

	auto DGameEngine::ReleaseGameMouseCapture() -> void
	{
		if (const std::shared_ptr<FGenericWindow> Window = CapturedMouseWindow.lock())
		{
			Window->SetCursorMode(ECursorMode::Free);
		}
		CapturedMouseWindow.reset();
		SetGameInputEnabled(false);
	}

	auto DGameEngine::HandleGameInputWindowFocus(
		const std::shared_ptr<FGenericWindow>& Window,
		bool bFocused) -> void
	{
		if (!bFocused && GameInputWindow.lock() == Window)
		{
			if (GameSurface) GameSurface->FocusLost();
			ReleaseGameMouseCapture();
		}
	}

	auto DGameEngine::HandleGameInputWindowClose(const std::shared_ptr<FGenericWindow>& Window) -> void
	{
		if (GameInputWindow.lock() == Window)
		{
			if (GameSurface) GameSurface->Retire();
			ReleaseGameMouseCapture();
		}
	}

#if !DURIN_BUILD_SHIPPING && defined(_WIN32)
	// Exercise the same transition in direct and HUD runs without relying on a pause menu.
	static auto ReviewPausedTravel(DGameEngine& Engine) -> void
	{
		auto* World = Engine.GetWorld();
		if (!World || !World->HasBegunPlay() || World->IsPaused() || Engine.IsPreparingMapChange()) return;
		const auto& Map = GetGameMapsSettings().GameDefaultMap;
		if (!Map || !Map->IsValid()) return;

		auto Complete = [Previous = TWeakObjectPtr<DWorld>(World)](const FMapChangeProgress& Progress) {
			if (Progress.Phase != EMapChangePhase::Committed)
			{
				if (auto* Active = Previous.Get()) Active->SetPaused(false);
			}
			DURIN_INFO("Paused travel {}: {} {}", Progress.Id, GetMapChangePhaseLabel(Progress.Phase), Progress.Diagnostic);
		};
		World->SetPaused(true);
		if (!Engine.OpenLevel({.Path = FSoftObjectPath(*Map), .bStartPlay = true, .OnComplete = std::move(Complete)}))
			World->SetPaused(false);
	}
#endif

	auto DGameEngine::HandleGameInputKeyDown(
		[[maybe_unused]] const std::shared_ptr<FGenericWindow>& Window,
		EKey Key,
		bool bRepeat) -> bool
	{
#if !DURIN_BUILD_SHIPPING && defined(_WIN32)
		if (Key == EKey::F9)
		{
			const auto* Review = std::getenv("DURIN_REVIEW_PAUSED_TRAVEL");
			if (Review && std::string_view(Review) == "1")
			{
				if (!bRepeat && Window && Window->IsFocused() && GameInputWindow.lock() == Window)
					ReviewPausedTravel(*this);
				return true;
			}
		}
#endif
		if (Key != EKey::Escape || bRepeat || CapturedMouseWindow.expired()) return false;
		ReleaseGameMouseCapture();
		return true;
	}

	auto DGameEngine::HandleGameInputMouseDown(
		const std::shared_ptr<FGenericWindow>& Window,
		EMouseButton Button) -> bool
	{
		if (Button != EMouseButton::Left || !CapturedMouseWindow.expired()) return false;
		return RequestGameMouseCapture(Window);
	}
}
