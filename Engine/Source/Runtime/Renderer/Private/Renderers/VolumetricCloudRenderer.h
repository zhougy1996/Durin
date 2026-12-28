#pragma once

#include "Renderers/RendererProfilingSamples.h"

#include "CoreMinimal.h"
#include "Shader/Shader.h"

#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "RHIResources.h"
#include "RDG/RDGDefinitions.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FPSOPrecacheData;
	struct FVolumetricCloudPassInputs;
	struct FCloudDensityReads;
	struct FSceneViewVolumetricCloudStatistics;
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
		using EQualityTier = FSpatial::EQualityTier;

		using FTimingQuerySink = void (*)(const FGPUTimingQueryRHIRef&, ERoute);
		static TRendererSampleChannel<FTimingQuerySink> TimingSamples;

		struct FRenderInput
		{
			bool bRequested = false;
			FParameters Parameters;
			const FSceneView* View = nullptr;
			EQualityTier QualityTier = FSpatial::DefaultQualityTier;
			uint64 SuccessfulSequence = 0;
			uint32 Width = 0;
			uint32 Height = 0;
			uint32 OutputWidth = 0;
			uint32 OutputHeight = 0;
		};

		static auto PrepareHistoryCandidate(const FTextureRHIRef& Spare, uint32 Width, uint32 Height) -> FTextureRHIRef;

		explicit FVolumetricCloudRenderer(FFullscreenGeometryResources& InFullscreenGeometry);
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
		auto AddSpatialPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs)
			-> FRDGTextureRef;
		auto AddTemporalPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs, FRDGTextureRef Spatial)
			-> FCloudTemporalGraphOutput;
		auto AddCompositePass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs, const FCloudTemporalGraphOutput& Temporal)
			-> FSceneColorGraphOutput;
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
			FSpatial::FRouteDecision Decision;
			uint64 PrimarySamples = 0;
			uint64 LightSamples = 0;
		};

		auto PrepareSpatialDraw(FRHICommandListImmediate& Commands, const FRenderInput& Input,
			FSpatial::FRouteDecision Route) -> FPreparedSpatialDraw;
		void AddSpatialDrawPass(FRDGBuilder& Graph, const FPreparedSpatialDraw& Draw, const FCloudDensityReads& Density,
			const FRDGTextureParameter& Depth, FRHISampler* Sampler, FRDGTextureRef Target, FSceneViewVolumetricCloudStatistics& Statistics);
		auto PrepareCompositeUniform(FRHICommandListImmediate& Commands, FIntPoint SceneExtent, FIntPoint CloudExtent,
			bool bHasShadow, ECloudHistoryStatus HistoryStatus, const FSceneView& View) -> FRHIUniformBufferRange;
		auto EnsureComputeResources_RenderThread() -> bool;
		auto EnsureFragmentResources_RenderThread(
			FRHICommandListImmediate& CommandList) -> bool;
		struct FState;
		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
