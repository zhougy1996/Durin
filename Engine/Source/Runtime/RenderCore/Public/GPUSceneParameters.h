#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"

namespace Durin
{
	// Scene bindings retain their logical SRVs through submission.
	struct FGPUSceneShaderParameters
	{
		FShaderResourceViewRHIRef GPUScenePrimitiveSceneData;
		FShaderResourceViewRHIRef GPUSceneInstanceSceneData;
		FShaderResourceViewRHIRef GPUSceneInstancePayloadData;
		FShaderResourceViewRHIRef GPUSceneInstanceIds;
	};
}
