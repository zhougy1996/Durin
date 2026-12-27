#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingLoadBalancer.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "RendererAPI.h"
#include "Tasks/Task.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/MeshPassTypes.h"

namespace Durin
{
	namespace RendererPrivate
	{
		class FGraphicsMinimalPipelineStateSet;
		struct FVisibleMeshDrawCommand;
		struct FMeshDrawCommandOverrideArgs;
		struct FMeshDrawCommandPassResult;
		struct FMeshDrawCommandPassStats;
		using FMeshCommandOneFrameArray = std::vector<FVisibleMeshDrawCommand>;
	}
	class FInstanceCullingManager;
	struct FInstanceCullingMergedContext;
	class FRHICommandListImmediate;
	struct FInstanceCullingTelemetry;
	struct FMeshDrawCommandStateCache;
	struct FViewFrustum;
	struct FSceneView;
	struct FSceneViewRenderOptions;

	RENDERER_API auto GetMeshDrawCommandOverrideArgs(const FInstanceCullingDrawParams& Parameters) -> RendererPrivate::FMeshDrawCommandOverrideArgs;

	struct FInstanceCullingView;

	// Only the mesh pass owns the context and the final command mapping.
	class FInstanceCullingContext final
	{
	public:
		explicit FInstanceCullingContext(RendererPrivate::EMeshPipelinePass InPass) : Pass(InPass) {}
		RENDERER_API FInstanceCullingContext(RendererPrivate::EMeshPipelinePass InPass,
			FInstanceCullingManager& Manager, const FSceneView& View, const FSceneViewRenderOptions& Options,
			FInstanceCullingTelemetry& Stats, bool bObserveVisibility, const FViewFrustum* Frustum = nullptr);
		FInstanceCullingContext(FInstanceCullingContext&&) noexcept = default;
		auto operator=(FInstanceCullingContext&&) noexcept -> FInstanceCullingContext& = default;
		FInstanceCullingContext(const FInstanceCullingContext&) = delete;
		auto operator=(const FInstanceCullingContext&) -> FInstanceCullingContext& = delete;
		auto IsForGraph(const FRDGBuilder& Graph) const -> bool;
		auto BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingDrawParams& Output,
			const Tasks::FTask& Setup = {}) -> bool;
		void SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& Visible,
			FGPUSceneDynamicContext& Submission, bool bMerge, uint32 InstanceCount);
		auto SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
			const RendererPrivate::FGraphicsMinimalPipelineStateSet& Pipelines, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands, FRHICommandList& Commands, FMeshDrawCommandStateCache* Cache = nullptr, RendererPrivate::FMeshDrawCommandPassStats* Statistics = nullptr) const -> RendererPrivate::FMeshDrawCommandPassResult;
		auto GetIndirectArgs() const -> std::span<const FRHIDrawIndexedIndirectArguments>
		{
			return bDirectFallback ? std::span<const FRHIDrawIndexedIndirectArguments>{} : std::span(IndirectArgs);
		}
		auto GetCandidateCount() const -> uint32 { return bCullInstances && !bDirectFallback ? Generic.GetTotalNumInstances() : 0; }
		auto GetBasePassRange(EMeshBasePass Bucket) const -> RendererPrivate::FMeshDrawCommandRun
		{
			return BasePassRanges[static_cast<uint32>(Bucket)];
		}
		auto GetPass() const -> RendererPrivate::EMeshPipelinePass { return Pass; }
		auto UsesGeneratedIds() const -> bool { return InstanceCullingManager != nullptr; }
		auto ObservesVisibility() const -> bool { return bCullInstances && bObserveVisibility; }
		auto IsCullingDispatched() const -> bool { return bDispatched; }

	private:
		friend class FInstanceCullingManager;
		friend struct FInstanceCullingMergedContext;
		void UseDirectFallback();
		void InvalidateInstanceIds();
		auto NumInstances() const -> uint32 { return bDirectFallback ? 0 : Generic.GetTotalNumInstances() + UnCulled.GetTotalNumInstances(); }

		// During deferred culling, the owning mesh pass stays in place through graph recording.
		FInstanceCullingManager* InstanceCullingManager = nullptr;
		const FInstanceCullingView* CullingView = nullptr;
		const FGPUSceneResourceParameters* Scene = nullptr;
		FInstanceCullingLoadBalancer Generic;
		FUnCulledInstanceLoadBalancer UnCulled;
		std::vector<FRHIDrawIndexedIndirectArguments> IndirectArgs;
		std::vector<uint32> DirectIds;
		FGPUSceneDynamicContext* DirectSubmission = nullptr;
		FInstanceCullingTelemetry* BuildStats = nullptr;
		std::array<RendererPrivate::FMeshDrawCommandRun, 3> BasePassRanges{};
		bool bValidIds = true;
		bool bDirectFallback = false;
		bool bDispatched = false;
		RendererPrivate::EMeshPipelinePass Pass;
		bool bCullInstances = false;
		bool bObserveVisibility = false;
	};
} // namespace Durin
