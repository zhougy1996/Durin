#include "Rendering/SceneInterface.h"
#include "Engine/World.h"
#include "Engine/ActorSpawnGuard.h"
#include "Logging/LogMacros.h"
#include "CoreGlobals.h"
#include "Containers/InlineAllocator.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"
#include "Tickable.h"

#include "Actors/GameMode.h"
#include "Actors/GameState.h"
#include "Actors/PlayerState.h"
#include "Actors/PlayerController.h"
#include "Components/ActorComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/ActorIterator.h"
#include "Engine/Level.h"
#include "Input/GameInputState.h"
#include <exception>

namespace Durin
{
	namespace
	{
		// Host and GC cleanup must finish even if a gameplay extension throws.
		template<typename F>
		void RunExitCallback(AActor& Actor, F Callback)
		{
			try { Callback(); }
			catch (const std::exception& Error) { DURIN_ERROR("World exit callback failed for {}: {}", Actor.GetObjectPath(), Error.what()); }
			catch (...) { DURIN_ERROR("World exit callback failed for {}.", Actor.GetObjectPath()); }
		}
	}

	FActorSpawnGuard::~FActorSpawnGuard()
	{
		if (Actor && Level.ContainsActor(Actor))
			RunExitCallback(*Actor, [&] { Level.DestroyActor(Actor); });
	}

	auto DWorld::TryStartPlay(DClass* GameModeClass) -> std::expected<void, std::string>
	{
		CheckGameThread();
		// Startup failure runs EndPlay synchronously, so start outside Tick and level callbacks.
		if (PlayState != EWorldPlayState::Stopped || !CanRun())
			return std::unexpected("World is not ready to start play.");
		PlayState = EWorldPlayState::Starting;
		std::expected<void, std::string> Result;
		try
		{
			if (GameModeClass)
			{
				Result = SetGameMode(GameModeClass);
				if (Result) Result = SpawnPlayActor();
			}
			if (Result && IsLive()) BeginPlay();
			if (Result && !IsLive()) Result = std::unexpected("World stopped during startup.");
		}
		catch (const std::exception& Error) { Result = std::unexpected(Error.what()); }
		catch (...) { Result = std::unexpected("Unknown exception during World startup."); }

		if (!Result) EndPlay();
		return Result;
	}

	auto DWorld::SetGameMode(DClass* GameModeClass) -> std::expected<void, std::string>
	{
		if (!CanConstructObjectOfClass(GameModeClass, AGameMode::StaticClass()))
			return std::unexpected("The requested game-mode class is not a constructible AGameMode.");
		AuthorityGameMode = Cast<AGameMode>(GetPersistentLevel()->SpawnActor(GameModeClass, "GameMode"));
		auto* Mode = GetGameMode();
		if (!Mode || !IsLive()) return std::unexpected("Could not spawn the requested game mode.");
		auto* StateClass = Mode->GetGameStateClass();
		if (!IsLive() || GetGameMode() != Mode) return std::unexpected("Game-state selection was interrupted.");
		if (!CanConstructObjectOfClass(StateClass, AGameState::StaticClass()))
			return std::unexpected("The game mode selected an invalid game-state class.");
		GameState = Cast<AGameState>(GetPersistentLevel()->SpawnActor(StateClass, "GameState"));
		if (!IsLive() || GetGameMode() != Mode || !GetGameState())
			return std::unexpected("Could not spawn the game state.");
		Mode->InitGameState();
		if (!IsLive() || GetGameMode() != Mode || !GetGameState())
			return std::unexpected("Game-state initialization was interrupted.");
		return {};
	}

	auto DWorld::SpawnPlayActor() -> std::expected<void, std::string>
	{
		auto* Mode = GetGameMode();
		const auto Login = Mode->Login();
		if (!Login) return std::unexpected(Login.error());
		auto* Player = *Login;
		auto CanContinue = [&] {
			return IsLive() && GetGameMode() == Mode && GetGameState() && ContainsActor(Player)
				&& Player->GetLevel() == GetPersistentLevel() && !Player->IsBeingDestroyed();
		};
		if (!CanContinue())
			return std::unexpected("Login did not complete with a controller in the persistent level.");
		LocalPlayerController = Player;
		auto* StateClass = Mode->GetPlayerStateClass();
		if (!CanContinue()) return std::unexpected("Player-state selection was interrupted.");
		if (!CanConstructObjectOfClass(StateClass, APlayerState::StaticClass()))
			return std::unexpected("The game mode selected an invalid player-state class.");
		auto* State = Cast<APlayerState>(SpawnActor(StateClass, {.Name = "PlayerState",
			.OverrideLevel = GetPersistentLevel(), .Owner = Player}));
		if (!CanContinue() || !GetGameState()->AddPlayerState(State))
			return std::unexpected("Could not register the local player state.");
		Player->PlayerState = State;
		auto Result = Mode->HandleStartingNewPlayer(Player);
		if (!Result) return Result;
		if (!CanContinue() || Player->GetPlayerState() != State)
			return std::unexpected("Starting the local player was interrupted.");
		return {};
	}

	auto DWorld::BeginPlay() -> void
	{
		PlayState = EWorldPlayState::WaitingForBeginPlay;
		Subsystems.BeginPlay();
		if (!IsLive()) return;
		if (auto* Mode = GetGameMode()) Mode->StartPlay();
		else NotifyBeginPlay();
	}

	auto DWorld::NotifyBeginPlay() -> void
	{
		if (PlayState != EWorldPlayState::WaitingForBeginPlay || !IsLive()) return;
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		PlayState = EWorldPlayState::DispatchingBeginPlay;
		try
		{
			for (auto* Actor : FActorRange(this))
			{
				if (!IsLive()) return;
				// A partially registered level owns its budgeted BeginPlay pass.
				if (Actor->GetLevel()->IsVisible()) Actor->DispatchBeginPlay();
			}
			if (!IsLive()) return;
			PlayState = EWorldPlayState::Playing;
			DispatchOverlapNotifications();
		}
		catch (...)
		{
			BeginTearingDown();
			throw;
		}
	}

	auto DWorld::SetTimeScale(float InTimeScale) -> bool
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (!std::isfinite(InTimeScale) || InTimeScale < 0.0f) return false;
		TimeScale = InTimeScale;
		return true;
	}

	auto DWorld::Tick(const FWorldTickContext& Context) -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (!CanRun()) return;
		const double ScaledDelta = static_cast<double>(Context.DeltaSeconds) * TimeScale;
		if (!std::isfinite(Context.DeltaSeconds) || Context.DeltaSeconds < 0.0f
			|| ScaledDelta > std::numeric_limits<float>::max()) return;
		const float GameplayDelta = static_cast<float>(ScaledDelta);
		if (WorldPartition) WorldPartition->CellActivationsThisFrame = 0;
		TGuardValue TickGuard(bInTick, true);
		const bool bPausedThisFrame = bPaused && !std::exchange(bSingleStepRequested, false);
		if (bPausedThisFrame) ClearPendingGameplayIntent();
		else Timers.StartFrame(GameplayDelta);
		if (auto* Controller = GetLocalPlayerController(); Controller && Context.GameInput)
		{
			if (!bPausedThisFrame) Controller->PreparePlayerInput(*Context.GameInput);
			else
			{
				// Observe releases during pause so held-source suppression can retire.
				auto& Actions = Controller->GetInputActions();
				Actions.SetDeviceBlocked(true, true);
				Actions.Evaluate(*Context.GameInput);
			}
		}
		if (!IsLive()) return;
		if (!bPausedThisFrame && HasBegunPlay())
		{
			struct FTickFrame
			{
				TInlineArray<DLevel*, 8> Started;
				~FTickFrame() { for (auto* Level : Started.View()) Level->TickRegistry.EndFrame(); }
			} Frame;
			for (const auto& Level : Levels)
			{
				Frame.Started.Push(Level.Get());
				Level->TickRegistry.StartFrame(GameplayDelta);
			}
			for (const ETickingGroup Group : {ETickingGroup::PrePhysics, ETickingGroup::Physics, ETickingGroup::PostPhysics})
			{
				if (!FTickRegistry::RunTickGroup(Frame.Started.View(), Group)) return;
				if (Group == ETickingGroup::Physics)
				{
					DispatchOverlapNotifications();
					if (!IsLive()) return;
				}
			}
		}
		if (!bPausedThisFrame)
		{
			Timers.Dispatch();
			if (!IsLive()) return;
		}
		FTickableGameObject::TickObjects(this, IsGameWorld() ? LEVELTICK_All : LEVELTICK_ViewportsOnly, bPausedThisFrame, GameplayDelta);
		if (IsLive() && RenderScene) RenderScene->UpdateEnvironmentLighting();
	}

	auto DWorld::EndPlay(EEndPlayReason Reason) -> void
	{
		BeginTearingDown();
		if (PlayState == EWorldPlayState::Stopped) return;
		requiref(IsIdle(), "Request shutdown through the host during World callbacks.");
		const bool bEnteredBeginPlay = HasEnteredBeginPlay();
		PlayState = EWorldPlayState::Stopped;
		if (bEnteredBeginPlay)
		{
			PendingOverlapNotifications.clear();
			ClearPendingGameplayIntent();
			// A live-only iterator would skip marked actors during GC of an unhosted World.
			for (const auto& Level : Levels)
			{
				const auto Actors = Level->GetActors();
				for (const auto& Actor : Actors)
					if (Actor) RunExitCallback(*Actor, [&] { Actor->RouteEndPlay(Reason); });
			}
			Subsystems.EndPlay();
		}
		// Failed login and deferred start can bypass Actor EndPlay entirely.
		if (auto* State = GameState.Get()) State->ClearPlayers();
		if (auto* Player = LocalPlayerController.Get()) Player->PlayerState.Reset();
		GameState.Reset();
		LocalPlayerController = nullptr;
		AuthorityGameMode = nullptr;
	}

	auto DWorld::SetPaused(bool bInPaused) -> void
	{
		if (bPaused == bInPaused) return;
		bPaused = bInPaused;
		bSingleStepRequested = false;
		ClearPendingGameplayIntent();
	}

	auto DWorld::GetGameMode() const -> AGameMode*
	{
		return AuthorityGameMode.Get();
	}

	auto DWorld::GetGameState() const -> AGameState*
	{
		auto* State = GameState.Get();
		return State && !State->IsBeingDestroyed() && ContainsActor(State) ? State : nullptr;
	}

	auto DWorld::GetLocalPlayerController() const -> APlayerController*
	{
		return LocalPlayerController.Get();
	}
} // namespace Durin
