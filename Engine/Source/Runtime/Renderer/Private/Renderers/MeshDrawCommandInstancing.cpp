#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Tasks/TaskScheduler.h"
#include "RHICommandList.h"
#include "RDG/RDG.h"
#include "RenderingThread.h"
#include "Renderers/InstanceCullingContext.h"
#include "InstanceUniformShaderParameters.h"
#include "SceneView.h"
#include "Profiling/Profiling.h"

namespace Durin::RendererPrivate
{
	FParallelMeshDrawCommandPass::FParallelMeshDrawCommandPass(EMeshPipelinePass InPass) : Pass(InPass), InstanceCullingContext(InPass) {}
	FParallelMeshDrawCommandPass::~FParallelMeshDrawCommandPass() { WaitForSetupTask(); }

	auto FParallelMeshDrawCommandPass::BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingDrawParams& Output) -> bool
	{
		if (SetupGraph != &Graph || bCommandsBuilt) return false;
		RecordingWidth = MeshRecordingWidth(GetMeshRecordingPolicy(), GetMaxNumDraws());
		bCommandsBuilt = InstanceCullingContext.BuildRenderingCommands(Graph, Output, SetupTask);
		return bCommandsBuilt;
	}

	auto FParallelMeshDrawCommandPass::Draw(FRHICommandList& Commands, uint32 StartIndex, uint32 NumMeshDrawCommands,
		const FMeshDrawCommandOverrideArgs& OverrideArgs, FMeshDrawCommandStateCache* StateCache) const -> bool
	{
		require(bFinalized || VisibleMeshDrawCommands.empty());
		if (VisibleMeshDrawCommands.empty()) return StartIndex == 0 && NumMeshDrawCommands == 0;
		if (RenderFrame != GRenderFrameCounterRenderThread) return false;
		return InstanceCullingContext.SubmitDrawCommands(VisibleMeshDrawCommands, MinimalPipelineStatePassSet,
			OverrideArgs, StartIndex, NumMeshDrawCommands, Commands, StateCache);
	}

	void FParallelMeshDrawCommandPass::DispatchPassSetup(uint32 NumDynamicElements, TMoveOnlyFunction<void()> Generate)
	{
		require(!SetupGraph && !SetupTask.IsValid());
		MaxNumDraws = static_cast<uint32>(VisibleMeshDrawCommands.size()) + NumDynamicElements;
		auto Setup = [this, Generate = std::move(Generate)]() mutable {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.MeshPassSetup");
			if (Generate) Generate();
			auto& Visible = VisibleMeshDrawCommands;
			if (Pass != EMeshPipelinePass::ShadowDepth)
			{
				// Dynamic builds and cached commands share a single pass order.
				const auto Less = [](const FVisibleMeshDrawCommand& A, const FVisibleMeshDrawCommand& B) {
					if (A.BasePass != B.BasePass) return A.BasePass < B.BasePass;
					if (A.BasePass == EMeshBasePass::Translucent)
					{
						if (A.SortDepth != B.SortDepth) return A.SortDepth > B.SortDepth;
						if (A.PrimitiveId != B.PrimitiveId) return A.PrimitiveId < B.PrimitiveId;
						if (A.SectionId != B.SectionId) return A.SectionId < B.SectionId;
					}
					else if (A.StateBucketId != B.StateBucketId) return A.StateBucketId < B.StateBucketId;
					return false;
				};
				if (!std::ranges::is_sorted(Visible, Less))
					std::ranges::stable_sort(Visible, Less);
			}
		};
		if ((!NumDynamicElements && MaxNumDraws < 2) || !IsTaskSchedulerRunning()) Setup();
		else SetupTask = Tasks::Launch("Renderer.MeshPassSetup", std::move(Setup));
	}

	auto FParallelMeshDrawCommandPass::DispatchInstanceSetup(FRDGBuilder& Graph, FGPUSceneDynamicContext& Submission,
		bool bMerge, uint32 InstanceCount) -> bool
	{
		return DispatchInstanceSetup(Graph, Submission, bMerge, InstanceCount, FInstanceCullingContext(Pass));
	}

	auto FParallelMeshDrawCommandPass::DispatchInstanceSetup(FRDGBuilder& Graph, FGPUSceneDynamicContext& Submission,
		bool bMerge, uint32 InstanceCount, FInstanceCullingContext&& Culling) -> bool
	{
		if (SetupGraph || Culling.GetPass() != Pass || !Culling.IsForGraph(Graph)) return false;
		SetupGraph = &Graph;
		InstanceCullingContext = std::move(Culling);
		auto Setup = [this, &Submission, bMerge, InstanceCount] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.InstanceSetup");
			InstanceCullingContext.SetupDrawCommands(VisibleMeshDrawCommands, Submission, bMerge, InstanceCount);
			bFinalized = true;
		};
		if ((!SetupTask.IsValid() && MaxNumDraws < 2) || !IsTaskSchedulerRunning())
		{
			WaitForSetupTask();
			Setup();
		}
		else SetupTask = Tasks::Launch("Renderer.InstanceSetup", std::move(Setup), SetupTask);
		return true;
	}

	void DispatchPassSetup(FMeshDrawCommandPassSet& Passes)
	{
		for (const auto& Entry : Passes.Entries)
			if (Entry) Entry->DispatchPassSetup();
	}
}
