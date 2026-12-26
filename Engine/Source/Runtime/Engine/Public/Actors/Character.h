#pragma once

#include "CoreMinimal.h"

#include "Actors/Pawn.h"
#include "Components/CharacterMovementComponent.h"

#include "Character.gen.h"

namespace Durin
{
	class DCapsuleComponent;

	// The actor origin is at the feet. Only the collision shape is offset.
	DCLASS()
	class ACharacter : public APawn
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit ACharacter(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto GetCharacterMovement() const -> DCharacterMovementComponent*;
		ENGINE_API auto GetMovementBase() const -> DPrimitiveComponent*;
		auto GetCapsuleComponent() const -> DCapsuleComponent* { return CapsuleComponent.Get(); }

	protected:
		ENGINE_API ACharacter(const FObjectInitializer& ObjectInitializer, double Radius, double HalfHeight);
		ENGINE_API virtual auto BuildMovementRequest(const FPawnControlIntent& Intent) -> FCharacterMovementRequest;
		virtual auto OnUnableToFollowBaseMove(const FVector3& Delta, const FHitResult& Hit) -> void {}
		virtual auto Landed(const FHitResult& Hit, const FVector3& ImpactVelocity) -> void {}
		virtual auto OnMovementModeChanged(ECharacterMovementMode Previous, uint8 PreviousCustomMode) -> void {}
		virtual auto GetCustomMovement(uint8 Id, double AvailableSeconds) -> FCustomMovementStep { return {}; }

	private:
		ENGINE_API auto GatherTickPrerequisites(std::vector<FTickFunction*>& Out) const -> void override;
		auto ShouldMoveWithoutIntent() const -> bool final { return true; }

		DPROPERTY()
		TObjectPtr<DCapsuleComponent> CapsuleComponent;

		friend class DCharacterMovementComponent;
	};
}
