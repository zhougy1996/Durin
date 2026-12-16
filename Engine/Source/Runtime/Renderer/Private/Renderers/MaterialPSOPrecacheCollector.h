#pragma once

#include "CoreMinimal.h"
#include "PSOPrecacheMaterial.h"
#include "RendererAPI.h"

namespace Durin::RendererPrivate
{
    RENDERER_API auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params,
        FPSOPrecacheDataArray& Initializers) -> FPSOCollectorResult;
}
