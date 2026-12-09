#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "RendererAPI.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ViewPreparationMath.h"

namespace Durin
{
	class FInstanceCullingManager;
	class FRHICommandListImmediate;
	struct FInstanceCullingTelemetry;
	struct FPreparedStaticMeshDraw;
	struct FMeshDrawCommandStateCache;
	struct FSceneView;

	// A contiguous span in instance scene data. Candidate offsets are local to
	// the view and draw argument indices are local to the context.
	struct FInstanceCullingRun
	{
		uint32 FirstInstance;
		uint32 PackedOffsets; // high 16: argument index, low 16: first candidate
		auto GetFirstCandidate() const -> uint32 { return PackedOffsets & 0xffffu; }
		auto GetArgumentIndex() const -> uint32 { return PackedOffsets >> 16; }
	};
	static_assert(sizeof(FInstanceCullingRun) == 8);

	struct FInstanceCullingAdmissionDiagnostics
	{
		size_t BelowThresholdCandidates = 0;
		size_t IncompatibleCandidates = 0;
		size_t PreparationUnavailableCandidates = 0;
	};


	RENDERER_API auto GetMeshDrawCommandOverrideArgs(const FInstanceCullingDrawParams& Parameters) -> RendererPrivate::FMeshDrawCommandOverrideArgs;

	struct FInstanceCullingView
	{
		FVector3 Location{};
		std::optional<FViewFrustum> Frustum;
	};

	// One pass's selection, graph-owned output and submission overrides. Shared
	// ownership keeps recording state alive across deferred graph callbacks.
	class FInstanceCullingContext final : public std::enable_shared_from_this<FInstanceCullingContext>
	{
	public:
		static constexpr uint32 InvalidArgument = UINT32_MAX;
		static constexpr size_t MinimumGroupCandidates = 64;
		static constexpr size_t MaximumCandidates = 65'536;
		static constexpr size_t MaximumGeneratedBytes = 4 * 1024 * 1024;
		RENDERER_API FInstanceCullingContext(std::shared_ptr<const FInstanceCullingView> InView, RendererPrivate::FMeshPassKey InPass, FInstanceCullingManager& InManager);
		RENDERER_API auto SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& VisibleMeshDrawCommands, std::span<const RendererPrivate::FMeshDrawCommandCullingPayload> Sources, size_t* Overflow = nullptr, size_t Budget = MaximumGeneratedBytes, FInstanceCullingAdmissionDiagnostics* Diagnostics = nullptr) -> bool;
		RENDERER_API auto BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute, bool bObserveVisibility, EGPUCullingFailure Failure) -> FInstanceCullingDrawParams;
		RENDERER_API auto SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands, FRHICommandList& Commands, FMeshDrawCommandStateCache* Cache = nullptr, RendererPrivate::FMeshDrawCommandPassStats* Statistics = nullptr) const -> RendererPrivate::FMeshDrawCommandPassResult;
		auto GetArgumentIndex(uint32 Draw) const -> uint32
		{
			return bDispatched && Draw < MeshDrawCommandInfos.size() ? MeshDrawCommandInfos[Draw].ArgumentIndex : InvalidArgument;
		}

		auto GetRuns() const -> std::span<const FInstanceCullingRun> { return Runs; }
		auto GetCandidateCount() const -> uint32 { return CandidateCount; }
		RENDERER_API auto GetCullingBufferBytes() const -> size_t;
		auto GetArguments() const -> std::span<const FRHIDrawIndexedIndirectArguments> { return Arguments; }
		auto IsCullingDispatched() const -> bool { return bDispatched; }

	private:
		friend class FInstanceCullingManager;
		friend struct FInstanceCullingContextTestAccess;
		auto RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void;
		std::vector<FInstanceCullingRun> Runs;
		uint32 CandidateCount = 0;
		std::vector<FRHIDrawIndexedIndirectArguments> Arguments;
		struct FMeshDrawCommandInfo
		{
			uint32 ArgumentIndex = InvalidArgument;
			RendererPrivate::FMeshDrawCommandRun Fallback;
		};
		// Exactly one entry per final visible command. Only merged GPU groups retain fallback sources.
		std::vector<FMeshDrawCommandInfo> MeshDrawCommandInfos;
		RendererPrivate::FMeshCommandOneFrameArray FallbackCommands;
		bool bDispatched = false;
		FInstanceCullingManager& Manager;
		std::shared_ptr<const FInstanceCullingView> View;
		RendererPrivate::FMeshPassKey Pass;
		FBufferRHIRef InstanceSceneData;
		std::vector<std::shared_ptr<FGPUSceneDynamicContext>> DynamicContexts;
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
		auto Prepare_RenderThread(EGPUCullingFailure Failure, bool bPrecachePipeline) -> bool;

	private:
		friend class FInstanceCullingContext;
		friend class FInstanceCullingManager;
		struct FState;
		std::unique_ptr<FState> State;
	};

	// Registered culling views for one graph's view family.
	class FInstanceCullingManager
	{
	public:
		RENDERER_API FInstanceCullingManager(FSceneUniformBuffer& InSceneUniforms, const FInstanceCullingResources& InResources);
		RENDERER_API auto RegisterView(const FSceneView& View, std::optional<FViewFrustum> Frustum = {}) -> uint32;
		RENDERER_API auto CreateContext(uint32 ViewId, RendererPrivate::FMeshPassKey Pass) -> std::shared_ptr<FInstanceCullingContext>;
		auto AddBatch(FInstanceCullingContext& Context, FInstanceCullingTelemetry& Telemetry, FInstanceCullingDrawParams& Output,
			bool bAsyncCompute, bool bObserveVisibility, EGPUCullingFailure Failure) -> void;
		auto EndDeferredCulling(FRDGBuilder& Graph) -> void;
		FSceneUniformBuffer& SceneUniforms;

	private:
		friend class FInstanceCullingContext;
		struct FDeferredBatch
		{
			FInstanceCullingContext* Context;
			FInstanceCullingTelemetry* Telemetry;
			FInstanceCullingDrawParams* Output;
			bool bAsyncCompute;
			bool bObserveVisibility;
			EGPUCullingFailure Failure;
		};

		auto BuildDeferredBatch(FRDGBuilder& Graph, std::span<const FDeferredBatch> Batches) -> bool;
		std::vector<FDeferredBatch> DeferredBatches;
		const FInstanceCullingResources& Resources;
		std::vector<std::shared_ptr<const FInstanceCullingView>> Views;
	};
} // namespace Durin
