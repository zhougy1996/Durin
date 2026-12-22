#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Engine/Actor.h"

#include "CameraActor.gen.h"

namespace Durin
{
	class DCameraComponent;
	class DWorld;

	DCLASS()
	class ACameraActor : public AActor
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit ACameraActor(const FObjectInitializer& ObjectInitializer);
		DPROPERTY(Edit, Category = "Camera")
		bool bAutoActivateForPlayer = false;
		ENGINE_API static auto FindAutoActivateCamera(const DWorld& World) -> ACameraActor*;
		ENGINE_API auto GetCameraComponent() const -> DCameraComponent*;

	private:
		DPROPERTY()
		TObjectPtr<DCameraComponent> CameraComponent;
	};
} // namespace Durin
