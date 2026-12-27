#include "Client/GameSurface.h"
#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaReview.h"

#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Client/SceneViewport.h"
#include "CoreGlobals.h"
#include "Components/SceneComponent.h"
#include "Engine/GameEngine.h"
#include "Engine/World.h"
#include "Logging/LogMacros.h"
#include "Window/GenericWindow.h"

namespace Durin
{
	FGameLayerHost::~FGameLayerHost() { Detach(); }

	auto FGameLayerHost::Bind(const std::shared_ptr<FGenericWindow>& Native) -> void
	{
		Detach();
		auto* CurrentWorld = Engine.GetWorld();
		auto* Controller = CurrentWorld ? CurrentWorld->GetLocalPlayerController() : nullptr;
		if (!Controller || !Native) return;
		World = CurrentWorld;
		Player = Controller;
		Window = Native;
		Layer = Controller->CreateGameLayer();
		if (Layer)
		{
			Root.SetStyleSet(Layer->StyleSet());
			Root.SetContent(Layer->Content());
		}
	}

	auto FGameLayerHost::IsCurrent() const -> bool
	{
		return Layer && !Window.expired() && World.IsValid() && World.Get() == Engine.GetWorld()
			&& Player.IsValid() && Player.Get() == World.Get()->GetLocalPlayerController();
	}

	auto FGameLayerHost::Detach() -> void
	{
		if (Layer)
		{
			Root.SetContent(nullptr);
			Root.SetStyleSet({});
			// A detached host may never paint again. Release its last HUD snapshot now.
			Root.Update();
		}
		if (bPausedHere && World.IsValid()) World.Get()->SetPaused(false);
		bPausedHere = bMenu = bRestoreCapture = bRestoreInput = false;
		Layer.reset();
		World.Reset();
		Player.Reset();
		Window.reset();
	}

	auto FGameSurface::Retire() -> void
	{
		Renderer.Retire();
		Batcher = {};
		Detach();
		Target.reset();
		Presented.reset();
		Navigation = {};
	}

	auto FGameSurface::Update(float Delta) -> void
	{
		auto Native = Engine.GameInputWindow.lock();
		auto View = Engine.GetMainSceneViewport();
		auto* CurrentWorld = Engine.GetWorld();
		auto* Controller = CurrentWorld ? CurrentWorld->GetLocalPlayerController() : nullptr;
		if (World.Get() != CurrentWorld || Player.Get() != Controller || Target.lock() != View
			|| Native != Window.lock() || (View && Generation != View->GetSceneGeneration()) || (Layer && !IsCurrent()))
		{
			Retire();
			if (!Controller || !Native || !View || !View->IsWindowBacked()) return;
			Target = View;
			Generation = View->GetSceneGeneration();
			Bind(Native);
			if (!Layer) return;
			Presented = std::make_shared<FViewportOutputReceipt>();
		}
		if (!Layer || !Native || !View) return;
		if (Presented && Presented->IsPresented(1, View->GetRHIViewport().GetReference()))
		{
			if (Mona::Review::CaptureSurfaces)
				DURIN_INFO("Mona review overlay receipt at {} ms from Core start", (FTime::Seconds() - GStartTime) * 1000.0);
			DURIN_INFO(STR("Mona game overlay presented on main viewport"));
			Presented.reset();
		}
		if (!Native->IsFocused() || Native->IsMinimized())
		{
			FocusLost();
			Navigation = {};
			return;
		}
		Navigate(Navigation.Poll(PollMenuGamepad(), Delta));
	}

	auto FGameLayerHost::Navigate(EMenuAction Action) -> void
	{
		if (Action == EMenuAction::None || !IsCurrent()) return;
		auto Native = Window.lock();
		if (!Native || !Native->IsFocused()) return;
		if (Action == EMenuAction::Toggle) Toggle(EMonaInputSource::Gamepad);
		else if (bMenu)
		{
			if (Action == EMenuAction::Back || Action == EMenuAction::Confirm)
				Dispatch({.Type = EMonaInput::Action, .Source = EMonaInputSource::Gamepad,
					.Action = Action == EMenuAction::Back ? EMonaAction::Back : EMonaAction::Accept});
			else if (Action == EMenuAction::Previous || Action == EMenuAction::Next)
				Root.Navigate(Action == EMenuAction::Previous ? EMonaNavigation::Previous : EMonaNavigation::Next,
					EMonaInputSource::Gamepad);
		}
	}

	auto FGameLayerHost::FocusLost() -> void
	{
		Root.CancelInteraction();
	}

	auto FGameLayerHost::Toggle(EMonaInputSource Source) -> void
	{
		auto Native = Window.lock();
		if (!IsCurrent() || !Native || !Native->IsFocused()) return;
		auto* CurrentWorld = World.Get();
		bMenu = !bMenu;
		Root.CancelInteraction();
		Layer->ShowMenu(bMenu);
		if (bMenu)
		{
			bPausedHere = !CurrentWorld->IsPaused();
			if (bPausedHere) CurrentWorld->SetPaused(true);
			bRestoreCapture = Engine.IsGameMouseCaptured();
			bRestoreInput = Engine.GetGameInputState().IsEnabled();
			Engine.ReleaseGameMouseCapture();
			Root.Navigate(EMonaNavigation::Next, Source);
		}
		else
		{
			if (std::exchange(bPausedHere, false)) CurrentWorld->SetPaused(false);
			if (std::exchange(bRestoreCapture, false)) Engine.RequestGameMouseCapture(Native);
			else Engine.SetGameInputEnabled(bRestoreInput);
			bRestoreInput = false;
		}
	}

	auto FGameLayerHost::Dispatch(FMonaInput Event) -> void
	{
		const bool Handled = Root.Dispatch(Event);
		if (Layer->TakeResumeRequest() || (!Handled && !Event.bRepeat && Event.GetAction() == EMonaAction::Back))
			Toggle(Event.Source);
	}

	auto FGameLayerHost::Keyboard(FMonaInput Event) -> bool
	{
		auto Native = Window.lock();
		if (!Native || !Native->IsFocused() || !IsCurrent()) return false;
		if (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::F10)
		{
			if (!Event.bRepeat) Toggle(Event.Source);
			return true;
		}
		if (!bMenu) return false;
		Dispatch(Event);
		return true;
	}

	auto FGameLayerHost::Pointer(EMonaInput Type, FVector2d Position, float WheelDelta, EKeyModFlags Mods) -> void
	{
		if (Type == EMonaInput::PointerLeave) return Root.PointerLeave();
		if (Type == EMonaInput::CaptureLost)
		{
			Root.LoseCapture();
			return;
		}
		auto Native = Window.lock();
		if (bMenu && Native && Native->IsFocused() && IsCurrent()) Dispatch({Type, FVector2f(Position), EKey::None, WheelDelta, Mods});
	}

	auto FGameLayerHost::Paint(FVector2f Logical) -> std::shared_ptr<const FMonaWindowElementList>
	{
		auto Native = Window.lock();
		if (!Native || !IsCurrent() || !Root.SetSurface(Logical, 1)) return {};
		auto* Pawn = Player.Get()->GetPawn();
		auto* Component = Pawn ? Pawn->GetRootComponent() : nullptr;
		Layer->UpdatePosition(Component ? std::optional(Component->GetWorldLocation()) : std::nullopt);
		if (bMenu && !Root.GetFocus() && Native->IsFocused()) Root.Navigate(EMonaNavigation::Next);
		if (Mona::Review::ForceRebuild) Root.RequestFullRebuild();
		return Root.Update();
	}

	auto FGameSurface::Prepare(const std::shared_ptr<FSceneViewport>& Viewport) -> Mona::FOverlayDraw
	{
		auto Native = Window.lock();
		if (Viewport != Target.lock() || Generation != Viewport->GetSceneGeneration() || !Native || Native->IsMinimized()) return {};
		const FVector2f Logical(Native->GetWindowSize());
		if (Logical.x <= 0 || Logical.y <= 0) return {};
		const double Start = Mona::Review::Now();
		auto List = Paint(Logical);
		if (!List) return {};
		auto Submission = Batcher.AddCachedElements(List, Logical, Viewport->GetDesiredSize(), &GetWidgetRoot());
		if (Mona::Review::CaptureSurfaces)
		{
			Submission.PrepareMilliseconds = Mona::Review::Now() - Start;
			Submission.SurfaceId = reinterpret_cast<uint64>(Viewport.get());
			Submission.Generation = Generation;
			Submission.PaintStats = GetWidgetRoot().GetLastPaintStats();
		}
		auto Draw = Renderer.Prepare(std::move(Submission));
		if (!Draw || !Presented) return Draw;
		return [Draw = std::move(Draw), Receipt = Presented](FRHICommandListImmediate& Cmd, FRHITexture* Target,
			FConsumedViewportOutputs& Outputs) {
			if (!Draw(Cmd, Target, Outputs)) return false;
			Receipt->RecordProduced(1);
			Outputs.Receipts.emplace_back(Receipt, 1);
			return true;
		};
	}
}
