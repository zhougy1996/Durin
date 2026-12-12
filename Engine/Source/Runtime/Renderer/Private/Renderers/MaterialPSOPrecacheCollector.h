#pragma once

#include "CoreMinimal.h"
#include "PSOPrecacheMaterial.h"
#include "RenderResourceCreation.h"
#include "RendererAPI.h"
#include "Shader/ShaderMapPreparation.h"

namespace Durin::RendererPrivate
{
    inline auto GetPSOShaderPreparationResult(const FShaderMapQueryResult& Query) -> FPSOCollectorResult
    {
        switch (Query.Status) {
        case ERenderResourceAvailability::Ready: return {EPSOCollectorPreparation::Ready};
        case ERenderResourceAvailability::Pending: return {EPSOCollectorPreparation::Pending};
        case ERenderResourceAvailability::Canceled: return {EPSOCollectorPreparation::Canceled};
        default: return {EPSOCollectorPreparation::Failed, Query.Error};
        }
    }
    RENDERER_API auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params,
        std::shared_ptr<FMaterialPSOCollectionResources>& Resources, const FRenderResourceGeneration& Generation,
        FPSOPrecacheDataArray& Initializers) -> FPSOCollectorResult;
}
