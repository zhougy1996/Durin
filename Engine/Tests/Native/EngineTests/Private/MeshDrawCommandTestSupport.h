#pragma once

#include "CoreMinimal.h"
#include "SceneTestAccess.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/InstanceCulling.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/StaticMeshSceneProxy.h"

namespace Durin::RendererPrivate
{
    // Synthetic passes have no renderer build phase. Start it before submitting instances.
    inline auto SetupMeshDrawCommands(FRDGBuilder& Graph, FMeshDrawCommandPassSet& Passes,
        FGPUSceneDynamicContext& Submission, bool bMerge, uint32 InstanceCount,
        std::unique_ptr<FInstanceCullingContext> Culling = {}) -> bool
    {
        if (!Passes.GPUSceneView.MatchesSubmission(Submission)) return false;
        if (Culling) Passes.Get(Culling->GetPass());
        for (const auto& Entry : Passes.Entries)
        {
            if (!Entry) continue;
            Entry->DispatchPassSetup();
            if (!Entry->DispatchInstanceSetup(Graph, Submission, bMerge, InstanceCount,
                Culling && Culling->GetPass() == Entry->GetPass() ? std::move(Culling) : std::make_unique<FInstanceCullingContext>(Entry->GetPass()))) return false;
        }
        return true;
    }

    class FStaticCommandTestProxy final : public FStaticMeshSceneProxy
    {
    public:
        using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
        auto DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void override
        {
            struct FDeclaration final : FRHIVertexDeclaration
            {
                FVertexDeclarationElementList Elements;
                auto GetElements() const -> const FVertexDeclarationElementList& override { return Elements; }
            };
            FMeshGeometryElement Element;
            Element.ElementId = 1;
            Element.Draw = {.bIndexed = false, .ElementCount = 3};
            Element.Vertices = {new FRHIBuffer(FRHIBufferCreateDesc::CreateVertex("StaticCommand", 36)), {36, 0, 12, 12}};
            auto Binding = std::make_unique<FStaticMeshBatchBinding>();
            auto* Declaration = new FDeclaration;
            Declaration->Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
            Binding->Declaration = Declaration;
            Binding->DeclarationElements = Declaration->Elements;
            Binding->Streams = {{0, Element.Vertices.Buffer, 0, 12}};
            Binding->NumVertices = 3;
            FMeshBatch Batch;
            Batch.PrimitiveIdMode = EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo;
            Batch.GeometryRecord = FMeshGeometryRecord::Publish(std::move(Binding), {Element}).value();
            Batch.SegmentIndex = 0;
            PDI->DrawMesh(Batch, 1.f, nullptr);
        }
    };

    inline void AddStaticCommandTestPrimitives(FScene& Scene, uint32 Count)
    {
        for (uint32 Index = 0; Index < Count; ++Index)
            FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(Index + 1),
                std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0));
        FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
    }

    inline auto AddTestMeshDrawCommand(FParallelMeshDrawCommandPass& Pass,
        FMeshDrawCommand Initializer, const FGraphicsMinimalPipelineStateInitializer& State, uint32 FirstInstanceInput) -> void
    {
        FMeshMaterialUniforms Material;
        Initializer.CachedPipelineId = Pass.GetPipelineStateId(State);
        const FMeshPassShaderBindings Bindings;
        FMeshDrawCommandBuildInput Input{nullptr, {}, nullptr, Bindings, Material, FirstInstanceInput};
        FDynamicPassMeshDrawListContext Context(Pass);
        auto& Command = Context.AddCommand(Initializer);
        Context.FinalizeCommand(Input, Command);
    }
}

namespace
{
    struct FTestMeshDeclaration final : public Durin::FRHIVertexDeclaration
    {
        Durin::FVertexDeclarationElementList Elements;
        auto GetElements() const -> const Durin::FVertexDeclarationElementList& override { return Elements; }
    };
}
