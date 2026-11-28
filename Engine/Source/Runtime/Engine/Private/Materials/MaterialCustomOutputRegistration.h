#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialCustomOutput.h"

namespace Durin
{
	// Engine node implementations register static schemas at module load, before compiler workers start.
	struct FMaterialCustomOutputRegistration
	{
		explicit FMaterialCustomOutputRegistration(const FMaterialCustomOutputDefinition& Definition);
	};
}
