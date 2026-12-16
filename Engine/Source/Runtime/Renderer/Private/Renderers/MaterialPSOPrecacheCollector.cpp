#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Materials/MaterialInterface.h"

#include "Materials/MaterialTypes.h"
#include "Renderers/MeshPassProcessor.h"
#include "RenderingThread.h"

namespace Durin
{
    struct FMaterialPSOCollectionResources
    {
        std::vector<std::unique_ptr<IPSOCollector>> Collectors;
        FRenderResourceGeneration Generation;
    };
}

namespace Durin::RendererPrivate
{
    auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params,
        std::shared_ptr<FMaterialPSOCollectionResources>& Resources, const FRenderResourceGeneration& Generation,
        FPSOPrecacheDataArray& Initializers) -> FPSOCollectorResult
    {
        CheckRenderingThread();
        if (!Params.Material || !Params.PreparationConfig.Version || Params.PreparationConfig.FeatureLevel != Params.FeatureLevel
            || Params.Material->Configuration.FeatureLevel != Params.FeatureLevel)
            return {EPSOCollectorPreparation::Failed, "Material PSO collection requires a matching resource and renderer configuration."};
        if (!Params.Material->IsPSORevisionInstalled()) return {EPSOCollectorPreparation::Pending};
        if (!Params.Material->IsRenderingThreadShaderMapComplete())
            return {EPSOCollectorPreparation::Failed, "Material PSO collection requires a complete render-thread shader map."};
        if (!Resources || Resources->Generation != Generation) {
            Resources = std::make_shared<FMaterialPSOCollectionResources>();
            Resources->Generation = Generation;
            const auto Path = EShadingPath::Deferred;
            for (int32 Index = 0; Index < FPSOCollectorCreateManager::GetPSOCollectorCount(Path); ++Index) {
                const auto Create = FPSOCollectorCreateManager::GetCreateFunction(Path, Index);
                if (!Create) continue;
                auto Collector = Create(Params.FeatureLevel);
                if (!Collector || Collector->PSOCollectorIndex != Index)
                    return {EPSOCollectorPreparation::Failed, "Registered PSO factory returned an incompatible collector."};
                if (auto* Mesh = dynamic_cast<FMeshPassProcessor*>(Collector.get())) {
                    const auto Result = Mesh->PreparePSOResources(Params, Generation);
                    if (!Result) continue;
                    if (Result->Status != EPSOCollectorPreparation::Ready) return *Result;
                }
                Resources->Collectors.push_back(std::move(Collector));
            }
        }

        for (const auto& Collector : Resources->Collectors) {
            const auto Start = Initializers.size();
            Collector->CollectPSOInitializers(Params.PreparationConfig, *Params.Material,
                Params.VertexFactoryData, Params.PrecachePSOParams, Initializers);
            for (auto& Data : std::span(Initializers).subspan(Start)) {
                Data.PSOCollectorIndex = Collector->PSOCollectorIndex;
                if (!Data.VertexFactoryType && Data.GetType() == FPSOPrecacheData::EType::Graphics)
                    Data.VertexFactoryType = Params.VertexFactoryData.VertexFactoryType;
            }
        }
        return {EPSOCollectorPreparation::Ready};
    }
}
