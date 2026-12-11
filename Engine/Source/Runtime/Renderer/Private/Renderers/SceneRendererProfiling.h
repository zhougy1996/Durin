#pragma once

#include "Renderers/RendererProfilingSamples.h"

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RDG/RDGDiagnostics.h"
#include "RHIResources.h"
#include "RHI.h"
#include "RHICommandList.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FRHITexture;
	struct FSceneRenderPlan;
	struct FAmbientOcclusionReadbacks;
	// Development-only recording failures exercise outcome propagation and abort.
	enum class ESceneRasterFailure : uint8
	{
		None,
		Forward,
		HybridBootstrap,
		ProductionDeferred,
		DirectionalShadow,
		GBuffer,
	};
	enum class EGPUCullingFailure : uint8
	{
		None, ShaderUnavailable, PipelineUnavailable, MetadataBudget, CommandAdmission,
	};
	// Simulates asynchronous resource preparation for route admission regressions.
	enum class EScenePreparationPending : uint8
	{
		None, AmbientOcclusion, CloudComposite, CloudTemporal
	};
	enum class EWaterVolumeReadback : uint8 { None, ViewTransmission, BedTransmission, RefractionOffset, SurfaceNormal, MouthSurface };

	// Feature-bounded development routes. This type is Renderer-private so
	// production submissions cannot request qualification-only execution.
	struct FRendererQualificationPolicy
	{
		bool bDisableISMInstanceRanges = false;
		bool bMeasureLocalLights = false;
		bool bMeasurePreparationCacheMemory = false;
		bool bDisableLightVolumeDepthTest = false;
		bool bUseAttenuationSphereForSpotVolumes = false;
		bool bForceClusteredLocalLights = false;
		bool bFailLocalLightAllocation = false;
		bool bFailPostProcessMaterialPreparation = false;
		bool bFailPostProcessMaterialBindings = false;
		bool bFailPostProcessMaterialView = false;
		bool bEnableGBuffer = false;
		bool bFailGBufferDebugUniform = false;
		bool bEnableDeferredDirectional = false;
		bool bOmitIsolatedLightingUniform = false;
		bool bEnableGroundTruthAmbientOcclusion = false;
		std::shared_ptr<const FAmbientOcclusionReadbacks> AmbientOcclusionReadbacks;
		bool bForceFragmentContactVisibility = false;
		bool bForceFragmentVolumetricCloud = false;
		bool bOmitCloudCompositeUniform = false;
		bool bOmitCloudSpatialUniform = false;
		bool bOmitCloudTemporalUniform = false;
		bool bOmitCloudSpatialDensity = false;
		EWaterVolumeReadback WaterVolumeReadback = EWaterVolumeReadback::None;
		bool bDisableWaterReflections = false;
		bool bFailWaterReflectionUniform = false;
		std::optional<uint64> RejectTranslucentPrimitive;
		std::optional<uint64> RejectWaterDepthPrimitive;
		std::optional<uint64> RejectWaterShadingPrimitive;
		EGPUCullingFailure GPUCullingFailure = EGPUCullingFailure::None;
		ESceneRasterFailure RasterFailure = ESceneRasterFailure::None;
		EScenePreparationPending PendingFeature = EScenePreparationPending::None;
		std::optional<uint64> PendingPrimitive;
		std::optional<uint64> RejectGBufferPrimitive;
		std::optional<uint64> PendingShadowPrimitive;
		std::optional<uint32> PendingShadowCascade;
		std::function<void(const FSceneRenderPlan&)> ObserveAdmittedDraws;

		auto ApplyPreparationPending(EScenePreparationPending Feature) const -> bool;
	};

	// Installs one render-thread qualification policy for the lexical duration
	// of a test/tool submission. The pipeline snapshots it once at submission entry.
	class RENDERER_API FScopedRendererQualificationPolicy final
	{
	public:
		explicit FScopedRendererQualificationPolicy(
			FRendererQualificationPolicy Policy);
		~FScopedRendererQualificationPolicy();

		FScopedRendererQualificationPolicy(
			const FScopedRendererQualificationPolicy&) = delete;
		auto operator=(const FScopedRendererQualificationPolicy&)
			-> FScopedRendererQualificationPolicy& = delete;

	private:
		FRendererQualificationPolicy Previous;
	};

	template<typename TimingQuerySink>
	class TScopedRendererGPUTimingQuery final
	{
	public:
		TScopedRendererGPUTimingQuery(
			FRHICommandListImmediate& InCommandList, TimingQuerySink InSink)
			: CommandList(InCommandList), Sink(InSink)
		{
			if (Sink == nullptr || !ShouldSampleRHIGPUTiming()) return;
			Query = GDynamicRHI->RHICreateGPUTimingQuery();
			if (Query) CommandList.BeginGPUTimingQuery(Query);
		}
		~TScopedRendererGPUTimingQuery() { End(); }
		TScopedRendererGPUTimingQuery(
			const TScopedRendererGPUTimingQuery&) = delete;
		auto operator=(const TScopedRendererGPUTimingQuery&)
			-> TScopedRendererGPUTimingQuery& = delete;
		auto End() -> void
		{
			if (Query && !bEnded)
			{
				CommandList.EndGPUTimingQuery(Query);
				bEnded = true;
			}
		}
		auto Commit() -> void
		{
			if (!Query || bCommitted) return;
			End();
			Sink(Query);
			bCommitted = true;
		}

	private:
		FRHICommandListImmediate& CommandList;
		TimingQuerySink Sink;
		FGPUTimingQueryRHIRef Query;
		bool bEnded = false;
		bool bCommitted = false;
	};

	RENDERER_API auto GetRendererQualificationPolicy() -> FRendererQualificationPolicy;
	RENDERER_API auto PublishSceneRenderGraphDiagnostics(
		const FRDGBuilder& Graph,
		FRDGCapture* OutCapture = nullptr) -> void;
}
