#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingLoadBalancer.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "RendererAPI.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/ViewPreparationMath.h"

namespace Durin
{
	class FInstanceCullingManager;
	struct FInstanceCullingMergedContext;
	class FRHICommandListImmediate;
	struct FInstanceCullingTelemetry;
	struct FMeshDrawCommandStateCache;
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

	// One pass's selection, graph-owned output and submission overrides. Shared
	// ownership keeps recording state alive across deferred graph callbacks.
	class FInstanceCullingContext final : public std::enable_shared_from_this<FInstanceCullingContext>
	{
	public:
		static constexpr uint32 InvalidArgument = UINT32_MAX;
		static constexpr size_t MaximumCandidates = 65'536;
		static constexpr size_t MaximumGeneratedBytes = 4 * 1024 * 1024;
		RENDERER_API FInstanceCullingContext(std::shared_ptr<const FInstanceCullingView> InView, RendererPrivate::EMeshPipelinePass InPass, FInstanceCullingManager& InManager);
		// Common pass setup, including direct-only submissions without a GPU context.
		static auto PrepareSubmission(RendererPrivate::FParallelMeshDrawCommandPass& Draws,
			const FGPUSceneDynamicContext* Submission, bool bMerge, uint32 InstanceCount) -> bool;
		// Setup borrows the sources. The submission keeps their GPUScene ranges alive through graph registration.
		RENDERER_API auto SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& VisibleMeshDrawCommands, std::span<const RendererPrivate::FMeshDrawInstance> Sources,
			const FGPUSceneDynamicContext* Submission, FInstanceCullingAdmissionDiagnostics* Diagnostics = nullptr, bool bMerge = true, size_t Budget = MaximumGeneratedBytes) -> bool;
		RENDERER_API auto SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
			const RendererPrivate::FGraphicsMinimalPipelineStateSet& Pipelines, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands, FRHICommandList& Commands, FMeshDrawCommandStateCache* Cache = nullptr, RendererPrivate::FMeshDrawCommandPassStats* Statistics = nullptr) const -> RendererPrivate::FMeshDrawCommandPassResult;
		auto HasIndirectArgs(uint32 Draw) const -> bool
		{
			return Draw < ArgumentIndices.size() && ArgumentIndices[Draw] != InvalidArgument;
		}
		auto GetArgumentIndex(uint32 Draw) const -> uint32
		{
			return bDispatched && HasIndirectArgs(Draw) ? ArgumentIndices[Draw] : InvalidArgument;
		}

		auto GetLoadBalancer() const -> const FInstanceCullingLoadBalancer& { return LoadBalancer; }
		auto GetCandidateCount() const -> uint32 { return CandidateCount; }
		RENDERER_API auto GetCullingBufferBytes() const -> size_t;
		auto GetArguments() const -> std::span<const FRHIDrawIndexedIndirectArguments> { return Arguments; }
		auto GetPass() const -> RendererPrivate::EMeshPipelinePass { return Pass; }
		auto IsCullingEnabled() const -> bool { return bCullInstances; }
		auto IsCullingDispatched() const -> bool { return bDispatched; }

	private:
		friend class FInstanceCullingManager;
		friend struct FInstanceCullingContextTestAccess;
		friend struct FInstanceCullingMergedContext;
		auto RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void;
		FInstanceCullingLoadBalancer LoadBalancer;
		uint32 CandidateCount = 0;
		std::vector<FRHIDrawIndexedIndirectArguments> Arguments;
		// One entry per final command. InvalidArgument selects direct submission.
		std::vector<uint32> ArgumentIndices;
		bool bCullInstances = true;
		bool bDispatched = false;
		FInstanceCullingManager& Manager;
		const FGPUSceneResourceParameters* Scene = nullptr;
		FInstanceCullingAdmissionDiagnostics Admission;
		std::shared_ptr<const FInstanceCullingView> View;
		RendererPrivate::EMeshPipelinePass Pass;
		size_t SceneCapacityBytes = 0;
		size_t StandaloneSceneCapacityBytes = 0;
		bool bBuilt = false;
	};

	// Shared by resource-only preparation and the rendering submission.
	class FInstanceCullingResources
	{
	public:
		RENDERER_API FInstanceCullingResources();
		RENDERER_API ~FInstanceCullingResources();
		auto Prepare_RenderThread() -> bool;

	private:
		friend class FInstanceCullingContext;
		friend struct FInstanceCullingSetup;
		friend class FInstanceCullingManager;
		struct FState;
		std::unique_ptr<FState> State;
	};

	// Registered culling views for one graph's view family.
	class FInstanceCullingManager
	{
	public:
		RENDERER_API FInstanceCullingManager(FRDGBuilder& InGraph, FSceneUniformBuffer& InSceneUniforms, FInstanceCullingResources& InResources);
		RENDERER_API auto RegisterView(const FSceneView& View, std::optional<FViewFrustum> Frustum = {}) -> uint32;
		RENDERER_API auto CreateContext(uint32 ViewId, RendererPrivate::EMeshPipelinePass Pass, bool bCullInstances = true) -> std::shared_ptr<FInstanceCullingContext>;
		RENDERER_API auto AddBatch(FMeshDrawCommandPassSet& Passes, RendererPrivate::EMeshPipelinePass Pass, FInstanceCullingTelemetry& Telemetry, FInstanceCullingDrawParams& Output,
			bool bAsyncCompute, bool bObserveVisibility) -> void;
		RENDERER_API auto BuildRenderingCommands(RendererPrivate::EMeshPipelinePass Pass) -> bool;
		FSceneUniformBuffer& SceneUniforms;

	private:
		friend class FInstanceCullingContext;
		friend struct FInstanceCullingSetup;
		struct FDeferredBatch
		{
			FInstanceCullingTelemetry* Telemetry;
			FInstanceCullingDrawParams* Output;
			bool bAsyncCompute;
			bool bObserveVisibility;
			FMeshDrawCommandPassSet* Passes;
		};

		auto DeclareBatch(FInstanceCullingMergedContext& Merged) -> void;
		FRDGBuilder& Graph;
		std::array<std::vector<FDeferredBatch>, RendererPrivate::MeshPassSlotCount> DeferredBatches;
		uint32 MaxStorageBytes = UINT32_MAX;
		uint32 MaxGroups = UINT32_MAX;
		FInstanceCullingResources& Resources;
		std::vector<std::shared_ptr<const FInstanceCullingView>> Views;
	};

	// Borrowed only during family setup. Tasks capture their pass context, never this scope.
	struct FInstanceCullingSetup
	{
		FInstanceCullingManager& Manager;
		const FGPUSceneDynamicContext& Submission;
		const FSceneViewRenderOptions& Options;

		auto SetupPass(FMeshDrawCommandPassSet& Draws, RendererPrivate::EMeshPipelinePass Pass, uint32 ViewId,
			FInstanceCullingDrawParams& Output, FInstanceCullingTelemetry& Stats, bool bObserveVisibility = false) const -> bool;
	};
} // namespace Durin
