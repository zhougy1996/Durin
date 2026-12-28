#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Rendering/MeshBatch.h"
#include "Renderers/GPUSceneRendering.h"

namespace Durin::RendererPrivate
{
    // Synthetic passes have no renderer build phase. Start it before submitting instances.
    inline auto SetupMeshDrawCommands(FRDGBuilder& Graph, FMeshDrawCommandPassSet& Passes,
        FGPUSceneDynamicContext& Submission, bool bMerge, uint32 InstanceCount) -> bool
    {
        if (!Passes.GPUSceneView.MatchesSubmission(Submission)) return false;
        for (const auto& Entry : Passes.Entries)
        {
            if (!Entry) continue;
            Entry->DispatchPassSetup();
            if (!Entry->DispatchInstanceSetup(Graph, Submission, bMerge, InstanceCount)) return false;
        }
        return true;
    }

    inline auto AddTestMeshDrawCommand(FParallelMeshDrawCommandPass& Pass,
        FMeshDrawCommand Initializer, const FGraphicsMinimalPipelineStateInitializer& State, const FVisibleMeshDrawCommand& Input) -> void
    {
        Initializer.CachedPipelineId = {};
        Initializer.bCached = Initializer.bFinalized = false;
        const FMeshBatch Mesh;
		const FDynamicPassMeshDrawListContext::FSource Source{.Mesh = Mesh, .SceneData = Input.SceneData,
			.BasePass = Input.BasePass, .bSpline = Input.bSpline, .SortDepth = Input.SortDepth, .PrimitiveId = Input.PrimitiveId};
		FDynamicPassMeshDrawListContext Context(Pass, Source);
        auto& Command = Context.AddCommand(Initializer, State);
        Context.FinalizeCommand(Command, Input.SectionId);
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
