#pragma once

#include "CoreMinimal.h"

#include "Actors/Character.h"
#include "AbilitySystemComponent.h"
#include "HealthComponent.h"
#include "InteractionComponent.h"
#include "SandboxAPI.h"

#include "PlayerPawn.gen.h"

namespace Durin
{
	class DCameraComponent;
	class DStaticMeshComponent;
}

namespace Durin::Sandbox
{
	// Owns the visible Sandbox graybox, its ground movement authority, and its gameplay camera.
	DCLASS()
	class APlayerPawn final : public ACharacter
	{
		GENERATED_BODY()
	public:
		SANDBOX_API explicit APlayerPawn(const FObjectInitializer& ObjectInitializer);
		SANDBOX_API auto BeginPlay() -> void override;

		auto GetAbilities() const -> DAbilitySystemComponent* { return Abilities.Get(); }
		auto GetFocusGrant() const -> FAbilityGrantHandle { return Focus; }
		auto GetMendGrant() const -> FAbilityGrantHandle { return Mend; }
		auto GetHealthComponent() const -> DHealthComponent* { return Health.Get(); }
		auto GetInteractionUser() const -> DInteractionUserComponent* { return InteractionUser.Get(); }
		auto GetVisualComponent() const -> DStaticMeshComponent* { return VisualComponent.Get(); }
		auto GetCameraComponent() const -> DCameraComponent* { return CameraComponent.Get(); }
		SANDBOX_API auto GetYawDegrees() const -> double;
		SANDBOX_API auto GetPitchDegrees() const -> double;

	private:
		auto BuildMovementRequest(const FPawnControlIntent& Intent) -> FCharacterMovementRequest override;

		DPROPERTY()
		TObjectPtr<DStaticMeshComponent> VisualComponent;

		DPROPERTY()
		TObjectPtr<DCameraComponent> CameraComponent;

		DPROPERTY()
		TObjectPtr<DHealthComponent> Health;

		DPROPERTY()
		TObjectPtr<DInteractionUserComponent> InteractionUser;

		DPROPERTY()
		TObjectPtr<DAbilitySystemComponent> Abilities;

		FAbilityGrantHandle Focus;
		FAbilityGrantHandle Mend;
	};
}
