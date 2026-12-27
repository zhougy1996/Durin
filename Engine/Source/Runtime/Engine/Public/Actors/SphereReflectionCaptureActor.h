#pragma once

#include "CoreMinimal.h"

#include "Engine/Actor.h"
#include "SphereReflectionCaptureActor.gen.h"

namespace Durin
{
	class DSphereReflectionCaptureComponent;

	// Authored scene placement for a Sphere Reflection Capture.
	DCLASS(DisplayName = "Sphere Reflection Capture", DefaultObjectName = "SphereReflectionCapture")
	class ASphereReflectionCaptureActor : public AActor
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit ASphereReflectionCaptureActor(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto GetSphereReflectionCaptureComponent() const -> DSphereReflectionCaptureComponent*;
	private:
		DPROPERTY()
		TObjectPtr<DSphereReflectionCaptureComponent> SphereReflectionCaptureComponent;
	};
}
