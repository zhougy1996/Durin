#include "Renderers/MaterialPSOPrecacheCollector.h"

#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshRendererShared.h"
#include "DynamicRHI.h"
#include "RenderingThread.h"
#include "Shader/ShaderMapPreparation.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
    struct FMaterialPSOCollectionResources
    {
        std::vector<std::unique_ptr<IPSOCollector>> Collectors;
        FShaderMapPreparation FixedShaders;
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
    struct FMeshPSOPrecacheResources::FState
    {
        FMeshMaterialShaderMapIdentity Identity;
        std::shared_ptr<const FMaterialShaderMap> Program;
        FPSOPrecacheVertexFactoryData VertexFactoryData;
        FRenderResourceGeneration Generation;
        FMeshPassShaders Shaders;
        FVertexDeclarationRHIRef Declaration;
        bool Ready = false;
    };
    FMeshPSOPrecacheResources::FMeshPSOPrecacheResources() = default;
    FMeshPSOPrecacheResources::~FMeshPSOPrecacheResources() { CheckRenderingThread(); }
    auto FMeshPSOPrecacheResources::Prepare(const FMeshPassProcessor& Processor, const FMaterialPSOPrecacheParams& Params,
        const FRenderResourceGeneration& Generation) -> FPSOCollectorResult
    {
        CheckRenderingThread();
        const auto& Program = Params.GetGameThreadShaderMap();
        if (!Program
            || Program->GetCompilationOutput().FeatureLevel != Params.FeatureLevel || Params.PreparationConfig.FeatureLevel != Params.FeatureLevel)
            return {EPSOCollectorPreparation::Failed, "Mesh PSO preparation requires a matching accepted program."};
        if (!State || State->Identity != Params.Material.ShaderMap || State->Program != Program
            || State->VertexFactoryData != Params.VertexFactoryData || State->Generation != Generation) {
            State = std::make_unique<FState>();
            State->Identity = Params.Material.ShaderMap; State->Program = Program;
            State->VertexFactoryData = Params.VertexFactoryData; State->Generation = Generation;
        }
        auto& S = *State;
        if (S.Ready) return {EPSOCollectorPreparation::Ready};
        if (!GDynamicRHI || !IsTaskSchedulerRunning()) return {EPSOCollectorPreparation::Failed, "Mesh PSO collection requires RHI and the task scheduler."};
        const auto Factory = FindMeshVertexFactory(Params.VertexFactoryData.VertexFactoryType->GetStableKey());
        if (!Factory) return {EPSOCollectorPreparation::Failed, "No mesh implementation for the prepared Vertex Factory."};
        const auto Fragment = Processor.GetFragmentShader(Params.Material.ShaderMap.BlendMode);
        if (!Fragment.Type || !Fragment.Resolve) return {EPSOCollectorPreparation::Failed, "Unsupported mesh pass fragment shader."};
        FPreparedShaderMapScope Prepared;
        const auto& P = Params.PrecachePSOParams;
        const FMeshPassProcessorBatch Batch{Params.Material, *Factory, {}, P.Topology, P.Participation};
        const auto Completion = Processor.PrepareShaders(Batch, Program, {}, S.Shaders);
        if (!Completion) return GetPSOShaderPreparationResult(Completion);
        const auto Elements = Params.VertexFactoryData.GetVertexElements();
        if (!Elements) return {EPSOCollectorPreparation::Failed, "Invalid precache vertex elements."};
        S.Declaration = GDynamicRHI->RHICreateVertexDeclaration(*Elements);
        if (!S.Declaration) return {EPSOCollectorPreparation::Failed, "Precache vertex declaration creation failed."};
        S.Ready = true; return {EPSOCollectorPreparation::Ready};
    }
    auto FMeshPSOPrecacheResources::GetShaders() const -> const FMeshPassShaders&
    { require(State && State->Ready); return State->Shaders; }
    auto FMeshPSOPrecacheResources::GetDeclaration() const -> FRHIVertexDeclaration*
    { require(State && State->Ready); return State->Declaration; }
    auto PrepareMaterialPSOs(const FMaterialPSOPrecacheParams& Params, std::shared_ptr<FMaterialPSOCollectionResources>& Resources,
        const FRenderResourceGeneration& Generation) -> FPSOCollectorResult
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
                if (auto* Mesh = dynamic_cast<FMeshPassProcessor*>(Collector.get()))
                    Mesh->GatherShaderPrerequisites(Params, Resources->FixedShaders);
                Resources->Collectors.push_back(std::move(Collector));
            }
        }
        const auto Fixed = Resources->FixedShaders.Poll();
        if (!Fixed) return GetPSOShaderPreparationResult(Fixed);
        for (auto& Collector : Resources->Collectors) {
            auto* Mesh = dynamic_cast<FMeshPassProcessor*>(Collector.get());
            if (!Mesh) continue;
            const auto Result = Mesh->PreparePSOResources(Params, Generation);
            if (!Result) Collector.reset();
            else if (Result->Status != EPSOCollectorPreparation::Ready) return *Result;
        }
        return {EPSOCollectorPreparation::Ready};
    }

    auto CollectMaterialPSOs(const FMaterialPSOPrecacheParams& Params, const std::shared_ptr<FMaterialPSOCollectionResources>& Resources)
        -> FPSOPrecacheDataArray
    {
        CheckRenderingThread();
        FPSOPrecacheDataArray Initializers;
        const auto Properties = MakePSOCollectionProperties(Params);
        for (const auto& Collector : Resources->Collectors) {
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
        return Initializers;
    }
}
