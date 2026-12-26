#include "Actors/GameMode.h"

#include "Actors/Controller.h"
#include "Actors/GameState.h"
#include "Actors/PlayerState.h"
#include "Actors/Pawn.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "Actors/PlayerController.h"
#include "Actors/PlayerStart.h"
#include "Engine/World.h"
#include "Engine/ActorSpawnGuard.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "Templates/GuardValue.h"
#include <exception>

namespace Durin
{
	AGameMode::AGameMode(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto AGameMode::GetGameStateClass() const -> DClass*
	{
		return AGameState::StaticClass();
	}

	auto AGameMode::GetPlayerStateClass() const -> DClass*
	{
		return APlayerState::StaticClass();
	}

	auto AGameMode::InitGameState() -> void
	{
	}

	auto AGameMode::GetPlayerControllerClass() const -> DClass*
	{
		return APlayerController::StaticClass();
	}

	auto AGameMode::GetDefaultPawnClass() const -> DClass*
	{
		return APawn::StaticClass();
	}

	auto AGameMode::ChoosePlayerStart(AController*) const -> APlayerStart*
	{
		auto* Level = GetLevel();
		auto* World = Level ? Level->GetWorld() : nullptr;
		if (!World) return nullptr;
		for (const TObjectPtr<AActor>& Actor : World->GetActors())
		{
			if (auto* Start = Cast<APlayerStart>(Actor.Get()); Start
				&& !Start->IsPendingKill()
				&& !Start->IsBeingDestroyed())
			{
				return Start;
			}
		}
		return nullptr;
	}

	auto AGameMode::StartPlay() -> void
	{
		if (auto* World = GetLevel()->GetWorld(); World && World->GetGameMode() == this)
			World->NotifyBeginPlay();
	}

	auto AGameMode::Login() -> std::expected<APlayerController*, std::string>
	{
		auto* World = GetLevel()->GetWorld();
		auto* Class = GetPlayerControllerClass();
		if (!World->IsLive() || World->GetGameMode() != this || !World->GetGameState())
			return std::unexpected("Controller selection was interrupted.");
		if (!CanConstructObjectOfClass(Class, APlayerController::StaticClass()))
			return std::unexpected("The game mode selected an invalid player-controller class.");
		auto* Controller = Cast<APlayerController>(GetLevel()->SpawnActor(Class, "LocalPlayerController"));
		if (!Controller) return std::unexpected("Could not spawn the local player controller.");
		return Controller;
	}

	auto AGameMode::HandleStartingNewPlayer(APlayerController* NewPlayer) -> std::expected<void, std::string>
	{
		return RestartPlayer(NewPlayer);
	}

	auto AGameMode::RestartPlayer(AController* NewPlayer) -> std::expected<void, std::string>
	try
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		auto* Level = GetLevel();
		auto* World = Level ? Level->GetWorld() : nullptr;
		auto CanContinue = [&] {
			return World && World->IsLive() && World->GetGameMode() == this
				&& !IsBeingDestroyed() && World->ContainsActor(NewPlayer) && !NewPlayer->IsBeingDestroyed();
		};
		if (!CanContinue()) return std::unexpected("Restart requires the active game mode and a live controller in its World.");

		if (bRestartingPlayer) return std::unexpected("Player restart is already in progress.");
		TGuardValue Guard(bRestartingPlayer, true);

		auto* Start = ChoosePlayerStart(NewPlayer);
		if (!CanContinue()) return std::unexpected("Player start selection was interrupted.");
		if (!World->ContainsActor(Start)) return std::unexpected("The World has no active player start.");
		if (NewPlayer->GetPawn()) return {};

		auto* PawnClass = GetDefaultPawnClass();
		if (!CanConstructObjectOfClass(PawnClass, APawn::StaticClass()))
			return std::unexpected("The game mode selected an invalid default-pawn class.");
		if (!CanContinue() || !World->ContainsActor(Start)) return std::unexpected("Pawn class selection was interrupted.");
		// In a running World, the ordinary spawn dispatches BeginPlay before possession.
		auto* Pawn = Cast<APawn>(World->SpawnActor(PawnClass, {.Name = "DefaultPawn",
			.OverrideLevel = Level, .Transform = Start->GetActorTransform()}));
		if (!Pawn || !Level->ContainsActor(Pawn))
			return std::unexpected("Could not spawn the default pawn at the selected player start.");
		FActorSpawnGuard Rollback{*Level, Pawn};
		if (!CanContinue()) return std::unexpected("Player spawn was interrupted.");
		NewPlayer->Possess(Pawn);
		if (!CanContinue()) return std::unexpected("Player possession was interrupted.");
		if (NewPlayer->GetPawn() != Pawn || Pawn->GetController() != NewPlayer)
			return std::unexpected("Could not possess the default pawn.");
		Rollback.Release();
		return {};
	}
	catch (const std::exception& Error) { return std::unexpected(Error.what()); }
	catch (...) { return std::unexpected("Unknown exception during player restart."); }
}
