#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"
#include "Threading/RunnableThread.h"

namespace Durin::RendererPrivate
{
    auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params,
        FPSOPrecacheDataArray& Initializers) -> FPSOCollectorResult
    {
        CheckGameThread();
        if (!Params.Material || !Params.PreparationConfig.Version || Params.PreparationConfig.FeatureLevel != Params.FeatureLevel
            || Params.Material->Configuration.FeatureLevel != Params.FeatureLevel)
            return std::unexpected("Material PSO collection requires a matching resource and renderer configuration.");
        const auto& Map = Params.Material->GetGameThreadShaderMap();
        if (!Map || !Map->IsComplete(Map->RequiredEntries))
            return std::unexpected("Material PSO collection requires a complete game-thread shader map.");

        constexpr auto Path = EShadingPath::Deferred;
        for (int32 Index = 0; Index < FPSOCollectorCreateManager::GetPSOCollectorCount(Path); ++Index) {
            const auto Create = FPSOCollectorCreateManager::GetCreateFunction(Path, Index);
            if (!Create) continue;
            auto Collector = Create(Params.FeatureLevel);
            if (!Collector || Collector->PSOCollectorIndex != Index)
                return std::unexpected("Registered PSO factory returned an incompatible collector.");
            const auto Start = Initializers.size();
            if (auto Result = Collector->CollectPSOInitializers(Params, Initializers); !Result) return Result;
            for (auto& Data : std::span(Initializers).subspan(Start)) {
                if (Data.PSOCollectorIndex == INDEX_NONE) Data.PSOCollectorIndex = Index;
                if (!Data.VertexFactoryType && Data.GetType() == FPSOPrecacheData::EType::Graphics)
                    Data.VertexFactoryType = Params.VertexFactoryData.VertexFactoryType;
            }
        }
        return {};
    }
}
