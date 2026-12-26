#pragma once

#include "CoreMinimal.h"

#include "Actors/Character.h"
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

		auto GetVisualComponent() const -> DStaticMeshComponent* { return VisualComponent.Get(); }
		auto GetCameraComponent() const -> DCameraComponent* { return CameraComponent.Get(); }
		SANDBOX_API auto GetYawDegrees() const -> double;
		auto GetPitchDegrees() const -> double { return PitchDegrees; }

	private:
		auto BuildMovementRequest(const FPawnControlIntent& Intent) -> FCharacterMovementRequest override;

		DPROPERTY()
		TObjectPtr<DStaticMeshComponent> VisualComponent;

		DPROPERTY()
		TObjectPtr<DCameraComponent> CameraComponent;

		double PitchDegrees = 0.0;
	};
}
