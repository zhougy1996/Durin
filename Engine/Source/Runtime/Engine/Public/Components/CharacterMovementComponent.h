#pragma once

#include "CoreMinimal.h"

#include "Components/PawnMovementComponent.h"
#include "DObject/ObjectKey.h"
#include "Math/Transform.h"

#include "CharacterMovementComponent.gen.h"

namespace Durin
{
	class ACharacter;
	class DPrimitiveComponent;
	struct FHitResult;

	enum class ECharacterMovementMode : uint8 { Disabled, Walking, Falling, Flying, Custom };

	struct FCharacterMovementRequest
	{
		FVector3 Direction{0.0};
		std::optional<double> YawDegrees;
	};

	// A native handler proposes one constant-velocity segment. The solver owns its sweep and clock.
	struct FCustomMovementStep
	{
		FVector3 Velocity{0.0};
		double Seconds = 0.0;
		ECharacterMovementMode NextMode = ECharacterMovementMode::Custom;
	};

	struct FCharacterMovementSettings
	{
		double MaxSpeed = 5.0;
		double Acceleration = 20.0;
		double Braking = 30.0;
		double Gravity = -20.0;
		double JumpSpeed = 7.0;
		double AirControl = 1.0;
		double MaxStepHeight = 0.45;
		double WalkableFloorZ = 0.7;
		double FloorProbeDistance = 0.08;
		double SkinWidth = 0.001;
		bool bIgnoreBaseRotation = false;
		bool bImpartBaseAngularVelocity = true;
		bool bImpartBaseVelocityX = true;
		bool bImpartBaseVelocityY = true;
		bool bImpartBaseVelocityZ = true;
	};

	DCLASS()
	class DCharacterMovementComponent final : public DPawnMovementComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DCharacterMovementComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto SetMovementMode(ECharacterMovementMode NewMode, uint8 CustomId = 0) -> void;
		auto GetMovementMode() const -> ECharacterMovementMode { return Mode; }
		auto GetCustomMovementMode() const -> uint8 { return CustomMode; }
		ENGINE_API auto IsGrounded() const -> bool;
		ENGINE_API auto GetMovementBase() const -> DPrimitiveComponent*;
		ENGINE_API auto GetImpartedMovementBaseVelocity() const -> FVector3;
		ENGINE_API auto BeginPlay() -> void override;
		ENGINE_API auto EndPlay(EEndPlayReason Reason) -> void override;
		ENGINE_API auto TickComponent(float DeltaSeconds) -> void override;
		FCharacterMovementSettings Settings;

	private:
		struct FBasedMovement
		{
			TObjectKey<DPrimitiveComponent> Component;
			FTransform Transform;
			FVector3 Feet{0.0};
			FVector3 LinearVelocity{0.0};
			FVector3 AngularVelocity{0.0};
		};

		auto NeedsPostPhysicsUpdate() const -> bool;
		auto SaveBaseLocation(DPrimitiveComponent* Base) -> void;
		auto UpdateBasedMovement(double DeltaSeconds) -> void;
		auto GetValidCharacter() const -> ACharacter*;
		auto PerformMovement(const FPawnControlIntent& Intent, float DeltaSeconds) -> void override;
		auto ProcessLanded(const FHitResult& Hit) -> void;

		FBasedMovement BasedMovement;
		ECharacterMovementMode Mode = ECharacterMovementMode::Walking;
		uint8 CustomMode = 0;
		uint8 TransitionDepth = 0;
	};
}
