#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/InstanceCulling.h"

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
                Culling && Culling->GetPass() == Entry->GetPass() ? std::move(*Culling) : FInstanceCullingContext(Entry->GetPass()))) return false;
        }
        return true;
    }

    inline auto AddTestMeshDrawCommand(FParallelMeshDrawCommandPass& Pass,
        FMeshDrawCommand Initializer, const FGraphicsMinimalPipelineStateInitializer& State, FMeshDrawInstance Instance) -> void
    {
        Initializer.CachedPipelineId = {};
        Initializer.bCached = Initializer.bFinalized = false;
        FDynamicPassMeshDrawListContext Context(Pass);
        auto& Command = Context.AddCommand(Initializer, State);
        Context.FinalizeCommand(Command, &Instance, Instance.SectionId);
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
