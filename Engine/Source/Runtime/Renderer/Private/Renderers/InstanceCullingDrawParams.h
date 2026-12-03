#pragma once

#include "CoreMinimal.h"
#include "GPUScene.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	struct FInstanceCullingDrawParams
	{
		FGPUSceneResourceParameters Scene;
		FRDGBufferParameter InstanceIdsBuffer;
		FRDGBufferParameter DynamicInstanceIdsBuffer;
		FRDGBufferParameter InstanceIdOffsetBuffer;
		FRDGBufferParameter DrawIndirectArgsBuffer;
		uint32 InstanceDataByteOffset = 0;
		uint64 IndirectArgsByteOffset = 0;
		RENDERER_API static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

}
