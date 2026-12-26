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
		struct FMeshDrawInstance;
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

	struct FInstanceCullingAdmissionDiagnostics
	{
		size_t OverflowCandidates = 0;
		size_t IncompatibleCandidates = 0;
		size_t PreparationUnavailableCandidates = 0;
	};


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
		RENDERER_API auto BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingDrawParams& Output,
			const Tasks::FTask& Setup = {}, uint32 MaxInstances = 0) -> bool;
		auto CanDefer(uint64 MaxInstances) const -> bool;
		auto SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& Visible,
			std::span<const RendererPrivate::FMeshDrawInstance> Sources, FGPUSceneDynamicContext& Submission,
			bool bMerge, uint32 InstanceCount) -> bool;
		RENDERER_API auto SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
			const RendererPrivate::FGraphicsMinimalPipelineStateSet& Pipelines, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands, FRHICommandList& Commands, FMeshDrawCommandStateCache* Cache = nullptr, RendererPrivate::FMeshDrawCommandPassStats* Statistics = nullptr) const -> RendererPrivate::FMeshDrawCommandPassResult;
		auto GetIndirectArgs() const -> std::span<const FRHIDrawIndexedIndirectArguments> { return IndirectArgs; }
		auto GetCandidateCount() const -> uint32 { return bCullInstances ? Generic.GetTotalNumInstances() : 0; }
		auto GetPass() const -> RendererPrivate::EMeshPipelinePass { return Pass; }
		auto UsesGeneratedIds() const -> bool { return InstanceCullingManager != nullptr; }
		auto ObservesVisibility() const -> bool { return bCullInstances && bObserveVisibility; }
		auto IsCullingDispatched() const -> bool { return bDispatched; }

	private:
		friend class FInstanceCullingManager;
		friend struct FInstanceCullingContextTestAccess;
		friend struct FInstanceCullingMergedContext;
		RENDERER_API auto SetupGeneratedCommands(RendererPrivate::FMeshCommandOneFrameArray& Visible,
			std::span<const RendererPrivate::FMeshDrawInstance> Sources, const FGPUSceneDynamicContext& Submission,
			bool bMerge) -> void;
		auto CanShareInstanceIds() const -> bool;
		auto RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void;
		RENDERER_API auto Initialize(FInstanceCullingManager& Manager, const FSceneView& View, const FViewFrustum* Frustum) -> void;
		auto NumInstances() const -> uint32 { return Generic.GetTotalNumInstances() + UnCulled.GetTotalNumInstances(); }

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
		FInstanceCullingAdmissionDiagnostics Admission;
		size_t SceneCapacityBytes = 0;
		size_t StandaloneSceneCapacityBytes = 0;
		bool bDispatched = false;
		RendererPrivate::EMeshPipelinePass Pass;
		bool bCullInstances = false;
		bool bObserveVisibility = false;
	};
} // namespace Durin
