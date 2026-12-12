#include "Renderers/MaterialPSOPrecacheCollector.h"

#include "Materials/MaterialTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshPassProcessor.h"
#include "RenderingThread.h"

namespace Durin
{
    struct FMaterialPSOCollectionResources
    {
        struct FEntry
        {
            std::unique_ptr<IPSOCollector> Collector;
            RendererPrivate::FMeshPassProcessor* PendingMesh;
        };
        std::vector<FEntry> Collectors;
        FRenderResourceGeneration Generation;
    };
}

namespace Durin::RendererPrivate
{
    static auto MakePSOCollectionProperties(const FMaterialPSOPrecacheParams& Params) -> FMaterialStaticProperties
    {
        FMaterialStaticProperties Properties;
        Properties.BlendMode = static_cast<EMaterialBlendMode>(Params.Material.ShaderMap.BlendMode.Value);
        Properties.ShadingModel = static_cast<EMaterialShadingModel>(Params.Material.ShaderMap.ShadingModel.Value);
        Properties.OpacityMaskThreshold = Params.Material.ShaderMap.OpacityMaskThreshold;
        Properties.bTwoSided = Params.Material.bTwoSided;
        Properties.bIsSky = Params.Material.bIsSky;
        Properties.DepthWritePolicy = Params.Material.DepthWritePolicy;
        return Properties;
    }
    auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params,
        std::shared_ptr<FMaterialPSOCollectionResources>& Resources, const FRenderResourceGeneration& Generation,
        FPSOPrecacheDataArray& Initializers) -> FPSOCollectorResult
    {
        CheckRenderingThread();
        if (!Params.PreparationConfig.Version || Params.PreparationConfig.FeatureLevel != Params.FeatureLevel
            || !Params.GetGameThreadShaderMap() || Params.GetGameThreadShaderMap()->GetCompilationOutput().FeatureLevel != Params.FeatureLevel)
            return {EPSOCollectorPreparation::Failed, "Material PSO collection requires a matching Renderer snapshot and accepted program."};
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
                auto* Mesh = dynamic_cast<FMeshPassProcessor*>(Collector.get());
                Resources->Collectors.push_back({std::move(Collector), Mesh});
            }
        }

        // Start every pass before waiting, and only revisit unfinished mesh preparations.
        bool Pending = false;
        for (auto& Entry : Resources->Collectors) {
            if (!Entry.PendingMesh) continue;
            const auto Result = Entry.PendingMesh->PreparePSOResources(Params, Generation);
            if (Result && Result->Status == EPSOCollectorPreparation::Pending) {
                Pending = true;
                continue;
            }
            Entry.PendingMesh = nullptr;
            if (!Result) Entry.Collector.reset();
            else if (Result->Status != EPSOCollectorPreparation::Ready) return *Result;
        }
        if (Pending) return {EPSOCollectorPreparation::Pending};

        const auto Properties = MakePSOCollectionProperties(Params);
        for (const auto& Entry : Resources->Collectors) {
            const auto& Collector = Entry.Collector;
            if (!Collector) continue;
            const auto Start = Initializers.size();
            Collector->CollectPSOInitializers(Params.PreparationConfig, *Params.GetGameThreadShaderMap(), Properties,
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
