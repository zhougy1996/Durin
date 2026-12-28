#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Actor.h"

#include "GameState.gen.h"

namespace Durin
{
	class APlayerState;

	// Tracks admitted players in join order. The persistent Level owns their lifetimes.
	DCLASS()
	class AGameState : public AActor
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit AGameState(const FObjectInitializer& ObjectInitializer);

		// Borrowed until the next membership change.
		auto GetPlayerArray() const -> const std::vector<TWeakObjectPtr<APlayerState>>& { return Players; }
		ENGINE_API auto AddPlayerState(APlayerState* Player) -> bool;
		ENGINE_API auto RemovePlayerState(APlayerState* Player) -> bool;

	protected:
		ENGINE_API auto EndPlay(EEndPlayReason Reason) -> void override;
		ENGINE_API auto OnActorDestroyed() -> void override;

	private:
		friend class DWorld;
		auto ClearPlayers() -> void;
		std::vector<TWeakObjectPtr<APlayerState>> Players;
	};
}
