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
    class FMeshPassProcessor;
    struct FMeshPassShaders;
    // Reusable native Shader/declaration cache. No material collection cursor or phase.
    class FMeshPSOPrecacheResources final
    {
    public:
        RENDERER_API FMeshPSOPrecacheResources();
        RENDERER_API ~FMeshPSOPrecacheResources();
        RENDERER_API auto Prepare(const FMeshPassProcessor& Processor, const FMaterialPSOPrecacheParams& Params,
            const FRenderResourceGeneration& Generation) -> FPSOCollectorResult;
        RENDERER_API auto GetShaders() const -> const FMeshPassShaders&;
        RENDERER_API auto GetDeclaration() const -> FRHIVertexDeclaration*;
    private:
        struct FState;
        std::unique_ptr<FState> State;
    };
    RENDERER_API auto PrepareMaterialPSOs(const FMaterialPSOPrecacheParams& Params, std::shared_ptr<FMaterialPSOCollectionResources>& Resources,
        const FRenderResourceGeneration& Generation) -> FPSOCollectorResult;
    RENDERER_API auto CollectMaterialPSOs(const FMaterialPSOPrecacheParams& Params, const std::shared_ptr<FMaterialPSOCollectionResources>& Resources)
        -> FPSOPrecacheDataArray;
}
