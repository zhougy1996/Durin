#pragma once

#include "CoreMinimal.h"
#include "Shader/Shader.h"

#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "RHIResources.h"
#include "RDG/RDGDefinitions.h"

namespace Durin
{
	class FRendererResourceCoordinator;
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FPSOPrecacheData;
	struct FVolumetricCloudPassInputs;
	struct FCloudDensityReads;
	struct FSceneRenderTelemetry;
	struct FRDGTextureParameter;
	struct FCloudTemporalGraphOutput;
	enum class ECloudHistoryStatus : int8;
	struct FSceneColorGraphOutput;
	struct FSceneView;
	struct FSceneViewTemporalContext;
	class FSceneViewState;

	// Owns the complete P1 GPU cloud producer and composition payloads. Scene
	// authoring remains outside this type: callers publish immutable parameters
	// and caller-owned texture targets for one view.
	class RENDERER_API FVolumetricCloudRenderer final
	{
	public:
		using FSpatial = FVolumetricCloudSpatialRenderer;
		using ERoute = FSpatial::ERoute;
		using ERouteReason = FSpatial::ERouteReason;
		using FParameters = FSpatial::FParameters;
		struct FTextureBindings
		{
			FRHITexture* BaseDensity = nullptr;
			FRHITexture* DetailDensity = nullptr;
			FRHITexture* Weather = nullptr;
			FRHITexture* SceneDepth = nullptr;
			FRHISampler* DensitySampler = nullptr;

			auto HasRequiredInputs() const -> bool { return BaseDensity && DetailDensity && SceneDepth && DensitySampler; }
		};
		using FExecutionCounters = FSpatial::FExecutionCounters;
		using EQualityTier = FSpatial::EQualityTier;

		using FTimingQuerySink = void (*)(const FGPUTimingQueryRHIRef&, ERoute);
		using FCaptureSink = void (*)(FRHITexture*, ERoute);
		static auto SetTimingQuerySink(FTimingQuerySink Sink) -> void;
		static auto SetCaptureSink(FCaptureSink Sink) -> void;

		struct FTargets
		{
			FTextureRHIRef Cloud;
		};

		struct FComputeTargets
		{
			FTextureRHIRef Cloud;
			FTextureViewRHIRef SampledView;
			FTextureViewRHIRef StorageView;
		};

		struct FRenderInput
		{
			bool bRequested = false;
			FTextureBindings Textures;
			FParameters Parameters;
			const FSceneView* View = nullptr;
			EQualityTier QualityTier = FSpatial::DefaultQualityTier;
			uint64 SuccessfulSequence = 0;
			uint32 Width = 0;
			uint32 Height = 0;
			uint32 OutputWidth = 0;
			uint32 OutputHeight = 0;
		};

		struct FRenderResult
		{
			FRHITexture* Cloud = nullptr;
			FExecutionCounters Counters;
		};

		static auto PrepareHistoryCandidate(const FTextureRHIRef& Spare, uint32 Width, uint32 Height) -> FTextureRHIRef;

		struct FTemporalReconstructionInput
		{
			FRHITexture* CurrentCloud = nullptr;
			const FSceneView* View = nullptr;
			const FSceneViewTemporalContext* TemporalContext = nullptr;
			FSceneViewState* ViewState = nullptr;
			FParameters Parameters;
			EQualityTier QualityTier = FSpatial::DefaultQualityTier;
			uint64 CloudHistoryKey = 0;
		};

		struct FTemporalReconstructionResult
		{
			FRHITexture* Cloud = nullptr;
			uint64 HistoryBytes = 0;
			bool bHistoryAccepted = false;
			bool bCandidatePublished = false;
		};

		FVolumetricCloudRenderer(FRendererResourceCoordinator& InCoordinator,
			FFullscreenGeometryResources& InFullscreenGeometry);
		~FVolumetricCloudRenderer();
		FVolumetricCloudRenderer(const FVolumetricCloudRenderer&) = delete;
		auto operator=(const FVolumetricCloudRenderer&)
			-> FVolumetricCloudRenderer& = delete;

		static auto DescribeFragmentTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;
		static auto DescribeComputeTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;
		static auto DescribeCompositeTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;
		auto EnsureDensitySampler_RenderThread() -> FRHISampler*;
		auto EnsureTemporalResources_RenderThread(FRHICommandListImmediate& CommandList) -> bool;
		auto EnsureCompositeResources_RenderThread(FRHICommandListImmediate& CommandList) -> bool;
		void CollectTemporalPSOInitializers(std::vector<FPSOPrecacheData>& Initializers) const;
		void CollectCompositePSOInitializers(std::vector<FPSOPrecacheData>& Initializers) const;
		auto PrepareRoute_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FRenderInput& Input,
			bool bFragmentTargetExpected,
			bool bComputeTargetExpected,
			std::vector<FPSOPrecacheData>* Initializers = nullptr) -> FSpatial::FRouteDecision;
		auto Render_RenderThread(FRHICommandListImmediate& CommandList,
			const FTargets* FragmentTargets,
			const FComputeTargets* ComputeTargets,
			const FRenderInput& Input) -> FRenderResult;
		auto AddSpatialPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs, const FCloudDensityReads& DensityReads)
			-> FRDGTextureRef;
		auto AddTemporalPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs, FRDGTextureRef Spatial)
			-> FCloudTemporalGraphOutput;
		auto ReconstructTemporal_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FTemporalReconstructionInput& Input
		)
			-> FTemporalReconstructionResult;
		auto AddCompositePass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs, const FCloudTemporalGraphOutput& Temporal)
			-> FSceneColorGraphOutput;
		auto Composite_RenderThread(FRHICommandListImmediate& CommandList,
			const FTargets& CompositeTargets, FRHITexture* SceneColor,
			FRHITexture* Cloud, FRHITexture* SceneDepth,
			FRHITexture* ShadowVisibility, bool bHistoryAvailable,
			bool bHistoryAccepted, const FSceneView& View)
			-> FRHITexture*;
		auto Composite_RenderThread(FRHICommandListImmediate& CommandList,
			const FTargets& CompositeTargets, FRHITexture* SceneColor,
			FRHITexture* Cloud, FRHITexture* SceneDepth,
			const FSceneView& View) -> FRHITexture*
		{
			return Composite_RenderThread(CommandList, CompositeTargets, SceneColor,
				Cloud, SceneDepth, nullptr, false, false, View);
		}
		auto ReleaseResources_RenderThread() -> void;

	private:
		struct FPreparedTemporalDraw
		{
			FRHIUniformBufferRange Uniform;
			FRHISampler* Sampler = nullptr;
		};

		auto PrepareTemporalDraw(FRHICommandListImmediate& Commands, const FSceneView& View, const FSceneViewTemporalContext& Temporal,
			const FParameters& Parameters, FSpatial::FExtent Extent, float HistoryWeight, bool bHistoryAccepted) -> FPreparedTemporalDraw;

		struct FPreparedSpatialDraw
		{
			FRHIUniformBufferRange Uniform;
			FSpatial::FViewportRect Viewport;
			FExecutionCounters Counters;
		};

		auto PrepareSpatialDraw(FRHICommandListImmediate& Commands, const FRenderInput& Input,
			FSpatial::FRouteDecision Route, bool bOmitUniform = false) -> FPreparedSpatialDraw;
		void AddSpatialDrawPass(FRDGBuilder& Graph, const FPreparedSpatialDraw& Draw, const FCloudDensityReads& Density,
			const FRDGTextureParameter& Depth, FRHISampler* Sampler, FRDGTextureRef Target, FSceneRenderTelemetry* Telemetry);
		auto AddTemporalReconstruction(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FRDGTextureRef Spatial,
			const FTemporalReconstructionInput& Input, bool bOmitUniform, FSceneRenderTelemetry* Telemetry) -> FCloudTemporalGraphOutput;
		auto PrepareCompositeUniform(FRHICommandListImmediate& Commands, FIntPoint SceneExtent, FIntPoint CloudExtent,
			bool bHasShadow, ECloudHistoryStatus HistoryStatus, const FSceneView& View) -> FRHIUniformBufferRange;
		auto EnsureComputeResources_RenderThread() -> bool;
		auto EnsureFragmentResources_RenderThread(
			FRHICommandListImmediate& CommandList) -> bool;
		struct FState;
		FRendererResourceCoordinator& Coordinator;
		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
