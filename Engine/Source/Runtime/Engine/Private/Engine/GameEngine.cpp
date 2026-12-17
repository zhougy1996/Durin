#include "Tickable.h"
#include "Engine/GameEngine.h"
#include "Engine/MapChange.h"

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
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "Application/MonaApplication.h"
#include "Client/SceneViewport.h"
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
		if (!DEngine::Init(Context))
		{
			if (bShutdownRequested) FailStartup("Game engine services could not initialize.");
			return false;
		}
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
		return StartGame();
	}

	auto DGameEngine::ShouldDrawStartupScene() const -> bool
	{
		const auto Progress = GetMapChangeProgress();
		return StartupState == EHostStartupState::Pending && Progress && Progress->Phase == EMapChangePhase::Committed;
	}

	auto DGameEngine::AdvanceStartup() -> void
	{
		if (bShutdownRequested || IsEngineExitRequested() || GetStartupState() != EHostStartupState::Pending) return;

		const auto Progress = GetMapChangeProgress();
		if (!Progress) { FailStartup("The default map change is no longer available."); return; }
		if (Progress->Phase == EMapChangePhase::Committed)
		{
			const auto& Viewport = GetMainSceneViewport();
			if (!Viewport) { FailStartup("The game startup scene viewport is no longer available."); return; }
			const auto Presentation = Viewport->QueryPresentation(GetSceneGeneration());
			if (Presentation == EScenePresentationState::Failed) { FailStartup("The committed game scene could not render for presentation."); return; }
			if (Presentation == EScenePresentationState::Presented) CompleteStartup();
		}
		else if (Progress->Phase == EMapChangePhase::Failed || Progress->Phase == EMapChangePhase::Canceled)
			FailStartup(Progress->Diagnostic);
	}
	auto DGameEngine::Tick(float DeltaSeconds, bool bIdleMode) -> void
	{
		if (bShutdownRequested || !std::isfinite(DeltaSeconds) || DeltaSeconds < 0.0f
			|| GetStartupState() != EHostStartupState::Ready) return;
		Super::Tick(DeltaSeconds, bIdleMode);
		if (!bShutdownRequested) FTickableGameObject::TickObjects(nullptr, LEVELTICK_All, false, DeltaSeconds);
	}

	auto DGameEngine::RequestSubsystemDeinitialization() -> void
	{
		ReleaseGameMouseCapture();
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
		if (!bFocused && GameInputWindow.lock() == Window) ReleaseGameMouseCapture();
	}

	auto DGameEngine::HandleGameInputWindowClose(const std::shared_ptr<FGenericWindow>& Window) -> void
	{
		if (GameInputWindow.lock() == Window) ReleaseGameMouseCapture();
	}

	auto DGameEngine::HandleGameInputKeyDown(
		const std::shared_ptr<FGenericWindow>&,
		EKey Key,
		bool bRepeat) -> bool
	{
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
