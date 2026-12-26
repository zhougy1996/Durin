#pragma once

#include "CoreMinimal.h"

#include "Actors/GameMode.h"
#include "GameplayTag.h"
#include "Engine/TimerManager.h"
#include "SandboxAPI.h"

#include "DefaultGameMode.gen.h"

namespace Durin { class DInteractionComponent; }

namespace Durin::Sandbox
{
	class APlayerPawn;
	enum class EInteractionKind : uint8 { BrassKey, Switch, Hazard, HealthPickup };

	// Selects the concrete controller and graybox pawn for the Sandbox local-player session.
	DCLASS()
	class ADefaultGameMode final : public AGameMode
	{
		GENERATED_BODY()
	public:
		SANDBOX_API explicit ADefaultGameMode(const FObjectInitializer& ObjectInitializer);
		SANDBOX_API auto GetPlayerControllerClass() const -> DClass* override;
		SANDBOX_API auto GetDefaultPawnClass() const -> DClass* override;
		auto GetTags() const -> const FGameplayTagDictionary& { return Tags; }
		SANDBOX_API auto ConfigureInteraction(DInteractionComponent& Target, EInteractionKind Kind) const -> void;
		auto ScheduleRespawn(APlayerPawn& Pawn) -> void;
		auto EndPlay(EEndPlayReason Reason) -> void override;

	private:
		FGameplayTagDictionary Tags;
		FTimerHandle Respawn;
	};
}
