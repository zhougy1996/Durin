#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	struct FGPUSceneResourceParameters;

	struct FInstanceCullingDrawParams
	{
		TRDGUniformBufferRef<FGPUSceneResourceParameters> Scene;
		FRDGBufferRef InstanceIds = nullptr;
		FRDGBufferRef DrawIndirectArgsBuffer = nullptr;
		// Resource bindings freeze at submission. Merge fills only the unbound CPU result.
		struct FResult
		{
			FRDGBufferInterval InstanceData;
			FRDGBufferInterval IndirectArgs;
		};
		FResult Result;
		RENDERER_API static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

}
