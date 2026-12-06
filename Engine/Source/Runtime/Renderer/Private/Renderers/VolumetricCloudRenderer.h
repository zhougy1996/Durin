#pragma once

#include "CoreMinimal.h"
#include "Shader/Shader.h"

#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "RHIResources.h"

namespace Durin
{
	class FRendererResourceCoordinator;
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FPSOPrecacheData;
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
			FPassShaderTexture BaseDensity;
			FPassShaderTexture DetailDensity;
			FPassShaderTexture Weather;
			FPassShaderTexture SceneDepth;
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
			const FRDGTextureParameter* GraphOutput = nullptr;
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

		struct FRenderPolicy
		{
			std::optional<FSpatial::FRouteDecision> PreparedRoute;
		};

		struct FRenderResult
		{
			FRHITexture* Cloud = nullptr;
			FExecutionCounters Counters;
		};

		struct FTemporalPassTargets
		{
			FTextureRHIRef Candidate;
			FPassShaderTexture PreviousCloud;
		};

		static auto PrepareHistoryCandidate(const FTextureRHIRef& Spare, uint32 Width, uint32 Height) -> FTextureRHIRef;

		struct FTemporalReconstructionInput
		{
			FPassShaderTexture CurrentCloud;
			const FSceneView* View = nullptr;
			const FSceneViewTemporalContext* TemporalContext = nullptr;
			FSceneViewState* ViewState = nullptr;
			FParameters Parameters;
			EQualityTier QualityTier = FSpatial::DefaultQualityTier;
			uint64 CloudHistoryKey = 0;
			const FTemporalPassTargets* GraphTargets = nullptr;
		};

		struct FTemporalReconstructionResult
		{
			FPassShaderTexture Cloud;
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
			const FRenderInput& Input,
			const FRenderPolicy& Policy) -> FRenderResult;
		auto ReconstructTemporal_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FTemporalReconstructionInput& Input
		)
			-> FTemporalReconstructionResult;
		auto Composite_RenderThread(FRHICommandListImmediate& CommandList,
			const FTargets& CompositeTargets, FPassShaderTexture SceneColor,
			FPassShaderTexture Cloud, FPassShaderTexture SceneDepth,
			FPassShaderTexture ShadowVisibility, bool bHistoryAvailable,
			bool bHistoryAccepted, const FSceneView& View)
			-> FRHITexture*;
		auto Composite_RenderThread(FRHICommandListImmediate& CommandList,
			const FTargets& CompositeTargets, FPassShaderTexture SceneColor,
			FPassShaderTexture Cloud, FPassShaderTexture SceneDepth,
			const FSceneView& View) -> FRHITexture*
		{
			return Composite_RenderThread(CommandList, CompositeTargets, SceneColor,
				Cloud, SceneDepth, nullptr, false, false, View);
		}
		auto CopySceneColor_RenderThread(FRHICommandListImmediate& Commands,
			const FTargets& Targets, FPassShaderTexture SceneColor) -> bool;
		auto ReleaseResources_RenderThread() -> void;

	private:
		auto EnsureComputeResources_RenderThread() -> bool;
		auto EnsureFragmentResources_RenderThread(
			FRHICommandListImmediate& CommandList) -> bool;
		struct FState;
		FRendererResourceCoordinator& Coordinator;
		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
