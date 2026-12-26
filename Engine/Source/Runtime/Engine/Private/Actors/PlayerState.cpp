#include "Actors/PlayerState.h"

#include "Actors/GameState.h"

namespace Durin
{
	APlayerState::APlayerState(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		bIsSpatiallyLoaded = false;
	}

	auto APlayerState::SetScore(double NewScore) -> bool
	{
		if (!std::isfinite(NewScore)) return false;
		Score = NewScore;
		return true;
	}

	auto APlayerState::LeaveGameState() -> void
	{
		if (auto* State = GameState.Get()) State->RemovePlayerState(this);
	}

	auto APlayerState::EndPlay(EEndPlayReason Reason) -> void
	{
		LeaveGameState();
		Super::EndPlay(Reason);
	}

	auto APlayerState::OnActorDestroyed() -> void
	{
		LeaveGameState();
		Super::OnActorDestroyed();
	}
}
