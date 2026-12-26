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

	// RDG owns these arguments through the readback copy pass. A pending
	// query retains only its own expected values and RHI readback.
	struct FInstanceCullingResult
	{
		std::vector<FRHIDrawIndexedIndirectArguments> Arguments;
		uint32 CandidateCount = 0;
		bool bDispatched = false;
	};

	// Only the mesh pass owns the context and the final command mapping.
	class FInstanceCullingContext final
	{
	public:
		static constexpr uint32 InvalidArgument = UINT32_MAX;
		static constexpr size_t MaximumCandidates = 65'536;
		static constexpr size_t MaximumGeneratedBytes = 4 * 1024 * 1024;
		explicit FInstanceCullingContext(RendererPrivate::EMeshPipelinePass InPass) : Pass(InPass) {}
		FInstanceCullingContext(const FInstanceCullingContext&) = delete;
		auto operator=(const FInstanceCullingContext&) -> FInstanceCullingContext& = delete;
		auto IsForGraph(const FRDGBuilder& Graph) const -> bool { return !GPU || GPU->Graph == &Graph; }
		auto BindGeneratedRanges(FRDGBuilder& Graph, FInstanceCullingDrawParams& Output) const -> bool;
		auto PrepareSubmission(RendererPrivate::FParallelMeshDrawCommandPass& Draws,
			const FGPUSceneDynamicContext& Submission, bool bMerge, uint32 InstanceCount) -> bool;
		// Setup borrows the sources. The submission keeps their GPUScene ranges alive through graph registration.
		RENDERER_API auto SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& VisibleMeshDrawCommands, std::span<const RendererPrivate::FMeshDrawInstance> Sources,
			const FGPUSceneDynamicContext* Submission, FInstanceCullingAdmissionDiagnostics* Diagnostics = nullptr, bool bMerge = true, size_t Budget = MaximumGeneratedBytes) -> bool;
		RENDERER_API auto SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
			const RendererPrivate::FGraphicsMinimalPipelineStateSet& Pipelines, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands, FRHICommandList& Commands, FMeshDrawCommandStateCache* Cache = nullptr, RendererPrivate::FMeshDrawCommandPassStats* Statistics = nullptr) const -> RendererPrivate::FMeshDrawCommandPassResult;
		auto HasIndirectArgs(uint32 Draw) const -> bool
		{
			return GPU && Draw < GPU->ArgumentIndices.size() && GPU->ArgumentIndices[Draw] != InvalidArgument;
		}
		auto GetArgumentIndex(uint32 Draw) const -> uint32
		{
			return IsCullingDispatched() && HasIndirectArgs(Draw) ? GPU->ArgumentIndices[Draw] : InvalidArgument;
		}

		auto GetGenericLoadBalancer() const -> const FInstanceCullingLoadBalancer& { require(GPU); return GPU->Work.Generic; }
		auto GetUnCulledLoadBalancer() const -> const FUnCulledInstanceLoadBalancer& { require(GPU); return GPU->Work.UnCulled; }
		auto GetCandidateCount() const -> uint32 { return GPU ? GPU->Work.Result.CandidateCount : 0; }
		RENDERER_API auto GetCullingBufferBytes() const -> size_t;
		auto GetGraphResult() const -> const FInstanceCullingResult& { require(GPU); return GPU->Work.Result; }
		auto GetArguments() const -> std::span<const FRHIDrawIndexedIndirectArguments>
		{
			if (!GPU) return {};
			return GetGraphResult().Arguments;
		}
		auto GetPass() const -> RendererPrivate::EMeshPipelinePass { return Pass; }
		auto UsesGeneratedIds() const -> bool { return GPU != nullptr; }
		auto ObservesVisibility() const -> bool { return bObserveVisibility; }
		auto IsCullingEnabled() const -> bool { return bCullInstances; }
		auto IsCullingDispatched() const -> bool { return GPU && GPU->Work.Result.bDispatched; }

	private:
		friend class FInstanceCullingManager;
		friend struct FInstanceCullingContextTestAccess;
		friend struct FInstanceCullingMergedContext;
		auto RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void;
		// Allocated once in RDG storage before setup. No callback needs the pass.
		struct FGraphWork
		{
			const FInstanceCullingView* View;
			FInstanceCullingLoadBalancer Generic;
			FUnCulledInstanceLoadBalancer UnCulled;

			auto NumInstances() const -> uint32 { return Generic.GetTotalNumInstances() + UnCulled.GetTotalNumInstances(); }

			FInstanceCullingResult Result;
			// Phase sealing publishes handles. RDG resolves their intervals after packing.
			FRDGBufferParameter VisibleRange;
			FRDGBufferParameter ArgumentRange;
		};
		struct FGeneratedWork
		{
			const FRDGBuilder* Graph;
			FGraphWork& Work;
			FSceneUniformBuffer SceneUniforms;
			const FGPUSceneResourceParameters* Scene;
			uint32 MaxStorageBytes;
			uint32 MaxGroups;
			// One entry per final command. InvalidArgument selects direct submission.
			std::vector<uint32> ArgumentIndices;
			FInstanceCullingAdmissionDiagnostics Admission;
			size_t SceneCapacityBytes = 0;
			size_t StandaloneSceneCapacityBytes = 0;
			bool bRegistered = false;
			bool bSealed = false;
		};
		std::unique_ptr<FGeneratedWork> GPU;
		RendererPrivate::EMeshPipelinePass Pass;
		bool bCullInstances = false;
		bool bObserveVisibility = false;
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
		RENDERER_API auto CreateContext(uint32 ViewId, RendererPrivate::EMeshPipelinePass Pass, bool bCullInstances = true, bool bObserveVisibility = false) -> std::unique_ptr<FInstanceCullingContext>;
		RENDERER_API auto RegisterPass(RendererPrivate::FParallelMeshDrawCommandPass& Pass,
			FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> bool;
		RENDERER_API auto SealPhase(RendererPrivate::EMeshPipelinePass Pass) -> bool;
		FSceneUniformBuffer& SceneUniforms;

	private:
		friend class FInstanceCullingContext;
		friend struct FInstanceCullingSetup;
		friend struct FInstanceCullingContextTestAccess;
		struct FRegistration
		{
			RendererPrivate::FParallelMeshDrawCommandPass& Pass;
			FInstanceCullingTelemetry& Telemetry;
			bool bAsyncCompute;
		};
		struct FPhase
		{
			std::vector<FRegistration> Registrations;
			bool bSealed = false;
		};

		auto DeclareBatch(FInstanceCullingMergedContext& Merged) -> void;
		FRDGBuilder& Graph;
		std::array<FPhase, RendererPrivate::MeshPassSlotCount> Phases;
		uint32 MaxStorageBytes = UINT32_MAX;
		std::array<uint32, 3> DispatchLimits{UINT32_MAX, UINT32_MAX, UINT32_MAX};
		uint32 MaxGroups = UINT32_MAX;
		FInstanceCullingResources& Resources;
		std::vector<const FInstanceCullingView*> Views;
	};

	// Borrowed only during family setup. Tasks capture their pass context, never this scope.
	struct FInstanceCullingSetup
	{
		FInstanceCullingManager& Manager;
		const FSceneViewRenderOptions& Options;
		bool bObserveVisibility;

		RENDERER_API auto AdmitPass(const RendererPrivate::FParallelMeshDrawCommandPass& Draws, uint32 ViewId,
			FInstanceCullingTelemetry& Stats) const -> std::unique_ptr<FInstanceCullingContext>;
	};
} // namespace Durin
