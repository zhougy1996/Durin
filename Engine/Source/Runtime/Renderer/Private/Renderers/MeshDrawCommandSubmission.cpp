#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Tasks/TaskScheduler.h"

namespace Durin::RendererPrivate
{
	auto GetMeshRecordingPolicy() -> EMeshRecordingPolicy
	{
		const char* Setting = std::getenv("DURIN_MESH_DRAW_RECORDING");
		const std::string_view Policy = Setting ? Setting : "auto";
		if (Policy == "serial") return EMeshRecordingPolicy::Serial;
		if (Policy == "parallel") return EMeshRecordingPolicy::Parallel;
		return EMeshRecordingPolicy::Auto;
	}

	auto MeshRecordingWidth(EMeshRecordingPolicy Policy, uint32 Estimate) -> uint32
	{
		if (Policy == EMeshRecordingPolicy::Serial || Estimate < 2) return 1;
		const uint32 DrawsPerList = Policy == EMeshRecordingPolicy::Parallel ? 1u : 64u;
		return std::min({std::max(1u, GetTaskSchedulerWorkerCount()), 8u, 1u + (Estimate - 1) / DrawsPerList});
	}

	void FParallelMeshDrawCommandPass::Dispatch(FRDGDispatchPassBuilder& Builder, const FInstanceCullingDrawParams& Params,
		FSceneViewRect Rect)
	{
		require(bCommandsBuilt && !HasPendingSetup());
		const auto Args = GetMeshDrawCommandOverrideArgs(Params);
		const auto Type = GetPass();
		FMeshDrawCommandRun Run{0, static_cast<uint32>(VisibleMeshDrawCommands.size())};
		uint32 SerialTail = 0;
		if (Type == EMeshPipelinePass::Sky || Type == EMeshPipelinePass::HybridSky)
			Run = InstanceCullingContext.GetBasePassRange(EMeshBasePass::Opaque);
		if (Type == EMeshPipelinePass::SortedTranslucency || Type == EMeshPipelinePass::Forward)
		{
			const auto Translucent = InstanceCullingContext.GetBasePassRange(EMeshBasePass::Translucent);
			if (Type == EMeshPipelinePass::SortedTranslucency) Run = Translucent;
			SerialTail = Translucent.NumCommands;
		}
		DispatchRanges(Builder, {Run.NumCommands, RecordingWidth, SerialTail},
			[this, Args, Rect, Base = Run.FirstCommand](FRHICommandList& List, uint32 First, uint32 Num) {
				return RecordRange(List, Args, Rect, Base + First, Num);
			});
	}

	bool FParallelMeshDrawCommandPass::RecordRange(FRHICommandList& Commands, const FMeshDrawCommandOverrideArgs& Args,
		FSceneViewRect Rect, uint32 First, uint32 Num) const
	{
		const auto Type = GetPass();
		if (Type == EMeshPipelinePass::HybridSky) SetViewportAndScissor(Commands, Rect, SceneDepthFar, SceneDepthFar);
		else SetViewportAndScissor(Commands, Rect);
		if (Type != EMeshPipelinePass::Forward) return Draw(Commands, First, Num, Args);

		// Forward buckets share one culling build, but start with independent draw state.
		bool Complete = true;
		for (const auto Bucket : {EMeshBasePass::Opaque, EMeshBasePass::Masked, EMeshBasePass::Translucent})
		{
			const auto Run = InstanceCullingContext.GetBasePassRange(Bucket);
			const uint32 Begin = std::max(First, Run.FirstCommand);
			const uint32 End = std::min(First + Num, Run.FirstCommand + Run.NumCommands);
			if (Begin < End) Complete &= Draw(Commands, Begin, End - Begin, Args);
		}
		return Complete;
	}
}
