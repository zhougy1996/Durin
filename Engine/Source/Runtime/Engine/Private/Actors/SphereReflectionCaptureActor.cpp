#include "Actors/SphereReflectionCaptureActor.h"
#include "Components/SphereReflectionCaptureComponent.h"

namespace Durin
{
	ASphereReflectionCaptureActor::ASphereReflectionCaptureActor(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
	{
		bIsSpatiallyLoaded = false;
		SphereReflectionCaptureComponent = CreateDefaultComponent<DSphereReflectionCaptureComponent>("SphereReflectionCaptureComponent");
		SetRootComponent(SphereReflectionCaptureComponent);
	}

	auto ASphereReflectionCaptureActor::GetSphereReflectionCaptureComponent() const -> DSphereReflectionCaptureComponent*
	{
		return SphereReflectionCaptureComponent.Get();
	}
}
