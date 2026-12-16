#pragma once

#include "CoreMinimal.h"
#include "PSOPrecacheMaterial.h"
#include "RenderResourceCreation.h"
#include "RendererAPI.h"

namespace Durin::RendererPrivate
{
    RENDERER_API auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params,
        std::shared_ptr<FMaterialPSOCollectionResources>& Resources, const FRenderResourceGeneration& Generation,
        FPSOPrecacheDataArray& Initializers) -> FPSOCollectorResult;
}
