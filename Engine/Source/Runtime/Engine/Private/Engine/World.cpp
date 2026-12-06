#include "Rendering/SceneInterface.h"
#include "Engine/World.h"
#include "WorldOperation.h"
#include "Tickable.h"

#include "Actors/GameMode.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Actors/PlayerStart.h"
#include "Components/ActorComponent.h"
#include "Components/PrimitiveComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Input/GameInputState.h"

namespace Durin
{
	namespace
	{
		auto PlayFailure(std::string_view Message) -> void
		{
			DURIN_WARN("Cannot begin World play: {}", Message);
		}

		auto RestartFailure(EPlayerRestartError Error, std::string Message) -> FPlayerRestartResult
		{
			return {Error, std::move(Message), nullptr};
		}
	}

	auto DWorld::BeginPlay(const FWorldPlayRequest& Request) -> void
	{
		if (Operation != EOperation::Idle)
			return PlayFailure("World operation is in progress.");
		FOperationScope OperationScope(*this, EOperation::BeginningPlay);
		return BeginPlayInternal(Request);
	}

	auto DWorld::BeginPlayInternal(const FWorldPlayRequest& Request) -> void
	{
		if (!CanDispatchSubsystems() || PlayState != EWorldPlayState::Stopped)
			return PlayFailure("The World must be stopped before play begins.");
		if (!RootLevel)
			return PlayFailure("The World has no active level.");

		AGameMode* ExpectedGameMode = nullptr;
		APlayerController* ExpectedController = nullptr;
		APawn* ExpectedPawn = nullptr;
		if (Request.GameModeClass)
		{
			if (!CanConstructObjectOfClass(Request.GameModeClass, AGameMode::StaticClass()))
				return PlayFailure("The requested game-mode class is not a constructible AGameMode.");

			DLevel* Level = RootLevel.Get();
			std::vector<TObjectPtr<AActor>> CreatedActors;
			auto Rollback = [&] {
				for (auto It = CreatedActors.rbegin(); It != CreatedActors.rend(); ++It)
				{
					if (*It && Level->ContainsActor(It->Get())) Level->DestroyActor(It->Get());
				}
				GameplaySession.reset();
				PlayState = EWorldPlayState::Stopped;
			};

			auto* GameMode = Cast<AGameMode>(Level->SpawnActor(Request.GameModeClass, "GameMode"));
			if (!GameMode) return PlayFailure("Could not spawn the requested game mode.");
			CreatedActors.emplace_back(GameMode);
			DClass* ControllerClass = GameMode->GetPlayerControllerClass();
			if (!CanConstructObjectOfClass(ControllerClass, APlayerController::StaticClass()))
			{
				Rollback();
				return PlayFailure("The game mode selected an invalid player-controller class.");
			}
			DClass* PawnClass = GameMode->GetDefaultPawnClass();
			if (!CanConstructObjectOfClass(PawnClass, APawn::StaticClass()))
			{
				Rollback();
				return PlayFailure("The game mode selected an invalid default-pawn class.");
			}
			APlayerStart* PlayerStart = GameMode->ChoosePlayerStart(*this);
			if (!PlayerStart || !ContainsActor(PlayerStart))
			{
				Rollback();
				return PlayFailure("The World has no active player start.");
			}

			auto* Controller = Cast<APlayerController>(Level->SpawnActor(ControllerClass, "LocalPlayerController"));
			if (!Controller)
			{
				Rollback();
				return PlayFailure("Could not spawn the local player controller.");
			}
			CreatedActors.emplace_back(Controller);
			auto* Pawn = Cast<APawn>(Level->SpawnActor(PawnClass, "DefaultPawn"));
			if (!Pawn)
			{
				Rollback();
				return PlayFailure("Could not spawn the default pawn.");
			}
			CreatedActors.emplace_back(Pawn);
			if (!Pawn->SetActorTransform(PlayerStart->GetActorTransform()))
			{
				Rollback();
				return PlayFailure("Could not place the default pawn at the selected player start.");
			}
			Controller->Possess(Pawn);
			if (Controller->GetPawn() != Pawn || Pawn->GetController() != Controller)
			{
				Rollback();
				return PlayFailure("Could not possess the default pawn.");
			}
			if (Request.ViewTargetOverride)
			{
				Controller->SetViewTarget(Request.ViewTargetOverride);
				if (Controller->GetViewTarget() != Request.ViewTargetOverride)
				{
					Rollback();
					return PlayFailure("Could not apply the requested view target.");
				}
			}

			GameplaySession = FNativeGameplaySession{
				.GameMode = GameMode,
				.LocalPlayerController = Controller,
				.DefaultPawn = Pawn,
				.RuntimeActors = CreatedActors};
			ExpectedGameMode = GameMode;
			ExpectedController = Controller;
			ExpectedPawn = Pawn;
			// Bootstrap callbacks may close admission before the notification batch starts.
			if (!CanDispatchSubsystems())
			{
				Rollback();
				return PlayFailure("Native gameplay bootstrap requested a lifecycle transition.");
			}
		}

		auto AbortBeginPlay = [this](std::string_view Message) {
			EndPlayInternal(PendingLevelTransition && !bShutdownRequested ? EEndPlayReason::LevelTransition : EEndPlayReason::Quit);
			PlayFailure(Message);
		};
		DLevel* CapturedLevel = RootLevel.Get();
		PlayState = EWorldPlayState::BeginningPlay;
		bBeginningSubsystemPlay = true;
		Subsystems.BeginPlay();
		bBeginningSubsystemPlay = false;
		if (!CanDispatchSubsystems() || PlayState != EWorldPlayState::BeginningPlay)
		{
			return AbortBeginPlay("Subsystem BeginPlay interrupted play.");
		}
		std::vector<TObjectPtr<AActor>> Actors;
		for (const auto& Level : Levels) Actors.append_range(Level->GetActors());
		for (const TObjectPtr<AActor>& Actor : Actors)
		{
			if (!CanDispatchSubsystems() || PlayState != EWorldPlayState::BeginningPlay || RootLevel.Get() != CapturedLevel) break;
			if (Actor
				&& !Actor->IsPendingKill()
				&& ContainsActor(Actor.Get())
				&& !Actor->IsBeingDestroyed()
				&& !Actor->HasBegunPlay())
			{
				Actor->DispatchBeginPlay();
			}
		}
		if (!CanDispatchSubsystems() || PlayState != EWorldPlayState::BeginningPlay || RootLevel.Get() != CapturedLevel)
		{
			return AbortBeginPlay("Play was interrupted by a gameplay callback.");
		}
		if (Request.GameModeClass
			&& (!GameplaySession
				|| GameplaySession->GameMode.Get() != ExpectedGameMode
				|| GameplaySession->LocalPlayerController.Get() != ExpectedController
				|| GameplaySession->DefaultPawn.Get() != ExpectedPawn
				|| !CapturedLevel->ContainsActor(ExpectedGameMode)
				|| !CapturedLevel->ContainsActor(ExpectedController)
				|| !CapturedLevel->ContainsActor(ExpectedPawn)
				|| ExpectedController->GetPawn() != ExpectedPawn
				|| ExpectedPawn->GetController() != ExpectedController))
		{
			return AbortBeginPlay("Native gameplay bootstrap was invalidated by a BeginPlay callback.");
		}
		PlayState = EWorldPlayState::Playing;
		DispatchOverlapNotifications();
		return;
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
		if (Operation != EOperation::Idle || bShutdownRequested || !Subsystems.IsInitialized()) return;
		const double ScaledDelta = static_cast<double>(Context.DeltaSeconds) * TimeScale;
		if (!std::isfinite(Context.DeltaSeconds) || Context.DeltaSeconds < 0.0f
			|| ScaledDelta > std::numeric_limits<float>::max()) return;
		const float GameplayDelta = static_cast<float>(ScaledDelta);
		ProcessPendingLevelTransition();
		if (WorldPartition) WorldPartition->CellActivationsThisFrame = 0;
		UpdateLevelStreaming();
		if (!CanDispatchSubsystems()) return;
		FOperationScope OperationScope(*this, EOperation::Ticking);
		DLevel* CapturedLevel = RootLevel.Get();
		bool bGameplay = HasBegunPlay() && CapturedLevel;
		const bool bPausedThisFrame = bPaused && !(bGameplay && std::exchange(bSingleStepRequested, false));
		if (bGameplay && bPausedThisFrame)
		{
			ClearPendingGameplayIntent();
			bGameplay = false;
		}
		if (bGameplay) Timers.StartFrame(GameplayDelta);
		if (bGameplay && GameplaySession && GameplaySession->LocalPlayerController && Context.GameInput)
			GameplaySession->LocalPlayerController->PreparePlayerInput(*Context.GameInput);
		else if (GameplaySession && GameplaySession->LocalPlayerController && Context.GameInput)
		{
			// Observe releases during pause so held-source suppression can retire.
			auto& Actions = GameplaySession->LocalPlayerController->GetInputActions();
			Actions.SetDeviceBlocked(true, true);
			Actions.Evaluate(*Context.GameInput);
		}
		// Recheck admission after callbacks; the operation scope keeps resources alive.
		auto CanContinueFrame = [&] { return bGameplay ? CanContinueTicking(CapturedLevel) : CanDispatchSubsystems(); };
		if (!CanContinueFrame()) return;
		// Registry cleanup must precede the operation scope applying stop requests.
		struct FTickFrameScope
		{
			std::span<const TObjectPtr<DLevel>> Started;
			~FTickFrameScope() { for (const auto& Level : Started) Level->TickRegistry.EndFrame(); }
		};
		FTickFrameScope FrameScope;
		if (bGameplay)
			for (const auto& Level : Levels)
			{
				Level->TickRegistry.StartFrame(GameplayDelta);
				FrameScope.Started = std::span(Levels).first(FrameScope.Started.size() + 1);
			}
		for (const ETickingGroup Group : {ETickingGroup::PrePhysics, ETickingGroup::Physics, ETickingGroup::PostPhysics})
		{
			if (!CanContinueFrame()) break;
			if (!std::ranges::all_of(FrameScope.Started, [Group](const auto& Level) { return Level->TickRegistry.RunTickGroup(Group); })) break;
			if (bGameplay && Group == ETickingGroup::Physics && CanContinueFrame()) DispatchOverlapNotifications();
		}
		if (bGameplay && CanContinueTicking(CapturedLevel)) Timers.Dispatch();
		if (CanContinueFrame())
		{
			const bool bEditorWorld = WorldType == EWorldType::Editor || WorldType == EWorldType::EditorPreview;
			FTickableGameObject::TickObjects(this, bEditorWorld ? LEVELTICK_ViewportsOnly : LEVELTICK_All, bPausedThisFrame, GameplayDelta);
		}
		if (CanDispatchSubsystems() && RenderScene) RenderScene->UpdateSkyLighting();
		if (CanDispatchSubsystems()) DPrimitiveComponent::ProcessPSOPrecacheRequests(this);
	}

	auto DWorld::CanContinueTicking(const DLevel* Level) const -> bool
	{
		return CanDispatchSubsystems() && HasBegunPlay()
			&& Level && Level->GetWorld() == this;
	}

	auto DWorld::EndPlay(EEndPlayReason Reason) -> void
	{
		if (PlayState == EWorldPlayState::EndingPlay) return;
		if (Operation != EOperation::Idle)
		{
			if (!PendingEndPlayReason) PendingEndPlayReason = Reason;
			return;
		}
		FOperationScope OperationScope(*this, EOperation::EndingPlay);
		EndPlayInternal(Reason);
	}

	auto DWorld::EndPlayInternal(EEndPlayReason Reason) -> void
	{
		Reason = PendingEndPlayReason.value_or(Reason);
		PendingEndPlayReason.reset();
		if (PlayState == EWorldPlayState::Stopped || PlayState == EWorldPlayState::EndingPlay) return;
		DLevel* CapturedLevel = RootLevel.Get();
		std::vector<TObjectPtr<AActor>> Actors;
		for (const auto& Level : Levels) Actors.append_range(Level->GetActors());
		PlayState = EWorldPlayState::EndingPlay;
		PendingOverlapNotifications.clear();
		Timers.Reset();
		bSingleStepRequested = false;
		ClearPendingGameplayIntent();
		for (auto It = Actors.rbegin(); It != Actors.rend(); ++It)
		{
			if (PlayState != EWorldPlayState::EndingPlay || RootLevel.Get() != CapturedLevel) break;
			if (*It
				&& !(*It)->IsPendingKill()
				&& ContainsActor(It->Get())
				&& !(*It)->IsBeingDestroyed()
				&& (*It)->HasBegunPlay())
			{
				(*It)->RouteEndPlay(Reason);
			}
		}
		if (GameplaySession && CapturedLevel)
		{
			const std::vector<TObjectPtr<AActor>> RuntimeActors = GameplaySession->RuntimeActors;
			for (auto It = RuntimeActors.rbegin(); It != RuntimeActors.rend(); ++It)
			{
				if (*It && CapturedLevel->ContainsActor(It->Get())) CapturedLevel->DestroyActor(It->Get());
			}
		}
		GameplaySession.reset();
		Subsystems.EndPlay();
		if (PlayState == EWorldPlayState::EndingPlay) PlayState = EWorldPlayState::Stopped;
	}

	auto DWorld::RestartPlayer(const FPlayerRestartRequest& Request) -> FPlayerRestartResult
	{
		if (Operation != EOperation::Idle || !GameplaySession || PlayState != EWorldPlayState::Playing || !RootLevel)
			return RestartFailure(EPlayerRestartError::NoGameplaySession, "The World has no active native gameplay session.");
		FOperationScope OperationScope(*this, EOperation::RestartingPlayer);
		DLevel* Level = RootLevel.Get();
		APlayerController* Controller = GameplaySession->LocalPlayerController.Get();
		AGameMode* GameMode = GameplaySession->GameMode.Get();
		if (!Controller || !Level->ContainsActor(Controller))
			return RestartFailure(EPlayerRestartError::ControllerUnavailable, "The local player controller is unavailable.");
		if (!GameMode || !Level->ContainsActor(GameMode))
			return RestartFailure(EPlayerRestartError::GameModeUnavailable, "The active game mode is unavailable.");

		Controller->UnPossess();
		if (APawn* PreviousPawn = GameplaySession->DefaultPawn.Get(); PreviousPawn && RootLevel->ContainsActor(PreviousPawn))
			RootLevel->DestroyActor(PreviousPawn);
		GameplaySession->DefaultPawn = nullptr;

		DClass* PawnClass = GameMode->GetDefaultPawnClass();
		if (!CanConstructObjectOfClass(PawnClass, APawn::StaticClass()))
			return RestartFailure(EPlayerRestartError::InvalidPawnClass, "The game mode selected an invalid default-pawn class.");
		APlayerStart* PlayerStart = GameMode->ChoosePlayerStart(*this);
		if (!PlayerStart || !ContainsActor(PlayerStart))
			return RestartFailure(EPlayerRestartError::MissingPlayerStart, "The World has no active player start.");
		auto* Pawn = Cast<APawn>(SpawnActorInternal(PawnClass, {.Name = "DefaultPawn"}, false));
		if (!Pawn) return RestartFailure(EPlayerRestartError::PawnSpawnFailed, "Could not spawn the replacement pawn.");
		GameplaySession->RuntimeActors.emplace_back(Pawn);
		if (!Pawn->SetActorTransform(PlayerStart->GetActorTransform()))
		{
			RootLevel->DestroyActor(Pawn);
			return RestartFailure(EPlayerRestartError::PawnPlacementFailed, "Could not place the replacement pawn.");
		}
		Controller->Possess(Pawn);
		if (Controller->GetPawn() != Pawn || Pawn->GetController() != Controller)
		{
			RootLevel->DestroyActor(Pawn);
			return RestartFailure(EPlayerRestartError::PossessionFailed, "Could not possess the replacement pawn.");
		}
		if (Request.ViewTargetOverride)
		{
			Controller->SetViewTarget(Request.ViewTargetOverride);
			if (Controller->GetViewTarget() != Request.ViewTargetOverride)
			{
				Controller->UnPossess();
				RootLevel->DestroyActor(Pawn);
				return RestartFailure(EPlayerRestartError::ViewTargetRejected, "Could not apply the replacement view target.");
			}
		}
		GameplaySession->DefaultPawn = Pawn;
		Pawn->DispatchBeginPlay();
		if (!CanDispatchSubsystems() || PlayState != EWorldPlayState::Playing
			|| RootLevel.Get() != Level
			|| !GameplaySession
			|| GameplaySession->GameMode.Get() != GameMode
			|| GameplaySession->LocalPlayerController.Get() != Controller
			|| PendingLevelTransition)
		{
			return RestartFailure(EPlayerRestartError::RestartAborted, "Player restart was superseded by a gameplay lifecycle transition.");
		}
		if (GameplaySession->DefaultPawn.Get() != Pawn || !Level->ContainsActor(Pawn))
			return RestartFailure(EPlayerRestartError::PawnSpawnFailed, "The replacement pawn was destroyed during BeginPlay.");
		if (!Pawn->HasBegunPlay() || Controller->GetPawn() != Pawn || Pawn->GetController() != Controller)
			return RestartFailure(EPlayerRestartError::RestartAborted, "Player restart relationships were invalidated during BeginPlay.");
		return {EPlayerRestartError::None, {}, Pawn};
	}

	auto DWorld::ProcessPendingLevelTransition() -> void
	{
		if (!PendingLevelTransition || Operation != EOperation::Idle) return;
		FOperationScope OperationScope(*this, EOperation::ChangingLevel);
		ActiveLevelTransition = std::move(PendingLevelTransition);
		PendingLevelTransition.reset();
		// Active ownership remains visible to GC across every transition callback.
		const FPendingLevelTransition Transition = *ActiveLevelTransition;
		EndPlayInternal(EEndPlayReason::LevelTransition);
		if (!bShutdownRequested && !IsPendingKill()
			&& SetRootLevelInternal(Transition.Level.Get(), Transition.bDestroyPreviousOwnedLevel)
			&& Transition.Level && Transition.bResumePlay && CanDispatchSubsystems())
			(void)BeginPlayInternal({.GameModeClass = Transition.GameModeClass});
		ActiveLevelTransition.reset();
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
		return GameplaySession && GameplaySession->GameMode ? GameplaySession->GameMode.Get() : nullptr;
	}

	auto DWorld::GetLocalPlayerController() const -> APlayerController*
	{
		return GameplaySession && GameplaySession->LocalPlayerController ? GameplaySession->LocalPlayerController.Get() : nullptr;
	}

	auto DWorld::GetDefaultPawn() const -> APawn*
	{
		return GameplaySession && GameplaySession->DefaultPawn ? GameplaySession->DefaultPawn.Get() : nullptr;
	}

} // namespace Durin
