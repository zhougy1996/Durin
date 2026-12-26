#include "Actors/GameState.h"

#include "Actors/PlayerState.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	AGameState::AGameState(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		bIsSpatiallyLoaded = false;
	}

	auto AGameState::AddPlayerState(APlayerState* Player) -> bool
	{
		auto* Level = GetLevel();
		auto* World = Level ? Level->GetWorld() : nullptr;
		if (!World || !World->IsGameWorld() || World->IsShutdownRequested() || World->GetPersistentLevel() != Level
			|| !World->ContainsActor(this) || !World->ContainsActor(Player) || Player->GetLevel() != Level
			|| IsBeingDestroyed() || Player->IsBeingDestroyed() || Player->GameState.IsValid())
			return false;

		Players.emplace_back(Player);
		Player->GameState = this;
		return true;
	}

	auto AGameState::RemovePlayerState(APlayerState* Player) -> bool
	{
		if (!Player) return false;
		const auto It = std::ranges::find(Players, Player, &TWeakObjectPtr<APlayerState>::Get);
		if (It == Players.end()) return false;
		Players.erase(It);
		Player->GameState.Reset();
		return true;
	}

	auto AGameState::ClearPlayers() -> void
	{
		for (const auto& Entry : Players)
			if (auto* Player = Entry.Get()) Player->GameState.Reset();
		Players.clear();
	}

	auto AGameState::EndPlay(EEndPlayReason Reason) -> void
	{
		ClearPlayers();
		Super::EndPlay(Reason);
	}

	auto AGameState::OnActorDestroyed() -> void
	{
		ClearPlayers();
		Super::OnActorDestroyed();
	}
}
