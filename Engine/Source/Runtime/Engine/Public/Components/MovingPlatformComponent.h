#pragma once

#include "CoreMinimal.h"

#include "Components/ActorComponent.h"
#include "DObject/ObjectKey.h"

#include "MovingPlatformComponent.gen.h"

namespace Durin
{
	class DPrimitiveComponent;

	// Drives a kinematic platform around its actor origin, independently of any riders.
	DCLASS()
	class DMovingPlatformComponent final : public DActorComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMovingPlatformComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto BeginPlay() -> void override;
		ENGINE_API auto TickComponent(float DeltaSeconds) -> void override;
		ENGINE_API auto EndPlay(EEndPlayReason Reason) -> void override;

		DPROPERTY(Edit, Category = "Platform")
		FVector3 LinearVelocity{0.0};

		DPROPERTY(Edit, Category = "Platform")
		FVector3 AngularVelocityDegrees{0.0};

		// Positive values reverse linear motion after each leg. Rotation remains continuous.
		DPROPERTY(Edit, Category = "Platform")
		double OneWaySeconds = 0.0;

	private:
		double TravelPhase = 0.0;
		TObjectKey<DPrimitiveComponent> PromotedRoot;
	};
}
