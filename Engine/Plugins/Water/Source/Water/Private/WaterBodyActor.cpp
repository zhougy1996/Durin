#include "WaterBodyActor.h"

namespace Durin
{
	AOceanActor::AOceanActor(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		Body = CreateDefaultComponent<DOceanBodyComponent>("WaterBody");
		SetRootComponent(Body);
	}

	ALakeActor::ALakeActor(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		Body = CreateDefaultComponent<DLakeBodyComponent>("WaterBody");
		SetRootComponent(Body);
	}

	ARiverActor::ARiverActor(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		Body = CreateDefaultComponent<DRiverBodyComponent>("WaterBody");
		SetRootComponent(Body);
	}
}
