#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Actor.h"

#include "PlayerState.gen.h"

namespace Durin
{
	class AGameState;

	// Player identity and score outlive possession and never refer to a specific Pawn.
	DCLASS()
	class APlayerState : public AActor
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit APlayerState(const FObjectInitializer& ObjectInitializer);

		auto GetGameState() const -> AGameState* { return GameState.Get(); }

		// Valid only while admitted. This identity is never saved or transferred between Worlds.
		auto GetPlayerId() const -> FObjectKey { return GameState.IsValid() ? FObjectKey(this) : FObjectKey{}; }
		auto GetScore() const -> double { return Score; }
		ENGINE_API auto SetScore(double NewScore) -> bool;

	protected:
		ENGINE_API auto EndPlay(EEndPlayReason Reason) -> void override;
		ENGINE_API auto OnActorDestroyed() -> void override;

	private:
		friend class AGameState;
		auto LeaveGameState() -> void;
		TWeakObjectPtr<AGameState> GameState;
		double Score = 0.0;
	};
}
