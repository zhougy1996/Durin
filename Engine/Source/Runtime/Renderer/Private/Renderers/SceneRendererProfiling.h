#pragma once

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
	enum class EWaterVolumeReadback : uint8 { None, ViewTransmission, BedTransmission, RefractionOffset };

	// Feature-bounded development routes. This type is Renderer-private so
	// production submissions cannot request qualification-only execution.
	struct FRendererQualificationPolicy
	{
		bool bDisableISMInstanceRanges = false;
		std::optional<uint32> LocalLightRecordBudget;
		bool bMeasureLocalLights = false;
		bool bMeasurePreparationCacheMemory = false;
		bool bFailLocalLightAllocation = false;
		bool bFailPostProcessMaterialPreparation = false;
		bool bFailPostProcessMaterialBindings = false;
		bool bFailPostProcessMaterialView = false;
		bool bEnableGBuffer = false;
		bool bFailGBufferDebugUniform = false;
		bool bEnableDeferredDirectional = false;
		bool bOmitIsolatedLightingUniform = false;
		bool bEnableGroundTruthAmbientOcclusion = false;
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

	using FSceneColorTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FPostProcessTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FGBufferTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FGPUCullingTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FDeferredDirectionalTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FVolumetricCloudTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FSortedTranslucencyTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FGroundTruthAmbientOcclusionTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FGroundTruthAmbientOcclusionFilterTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FGroundTruthAmbientOcclusionResolveTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	using FGroundTruthAmbientOcclusionFeatureTimingQuerySink = void (*)(
		const FGPUTimingQueryRHIRef& Query);
	// Color readback callbacks receive mip 0 / layer 0 in TransferRead and leave it there.
	// The separate GBuffer depth callback samples in GraphicsShaderRead.
	using FHDRSceneColorCaptureSink = void (*)(
		FRHICommandListImmediate& CommandList,
		FRHITexture* SceneColor,
		FRHITexture* PostProcessInput);
	using FGBufferCaptureSink = void (*)(
		FRHICommandListImmediate& CommandList,
		FRHITexture* Material,
		FRHITexture* Normals,
		FRHITexture* Surface,
		FRHITexture* BasePassColor);
	using FGBufferDepthCaptureSink = void (*)(FRHICommandListImmediate&, FRHITexture*);
	using FGBufferModelDataCaptureSink = void (*)(FRHICommandListImmediate&, FRHITexture*);
	using FDeferredDirectionalCaptureSink = void (*)(
		FRHICommandListImmediate& CommandList,
		FRHITexture* DeferredColor);
	using FGroundTruthAmbientOcclusionCaptureSink = void (*)(
		FRHICommandListImmediate& CommandList,
		FRHITexture* Visibility,
		bool bFiltered);
	using FSceneRenderGraphCaptureSink = void (*)(
		const FRDGCapture& Capture);
	// CPU observations must not opt the graph into detailed capture.
	using FSceneGraphStatisticsSink = void (*)(const FRDGStatistics& Statistics, uint32 SubmissionBatches);
	RENDERER_API void SetSceneGraphStatisticsSink(FSceneGraphStatisticsSink Sink);
	using FSceneGraphAuthoringTimingSink = void (*)(uint64 Nanoseconds);
	RENDERER_API auto SetSceneGraphAuthoringTimingSink(FSceneGraphAuthoringTimingSink Sink) -> void;
	auto GetSceneGraphAuthoringTimingSink() -> FSceneGraphAuthoringTimingSink;
	RENDERER_API auto SetSceneInitViewsTimingSink(FSceneGraphAuthoringTimingSink Sink) -> void;
	auto GetSceneInitViewsTimingSink() -> FSceneGraphAuthoringTimingSink;

	// Development seam receiving each explicitly requested Scene Color GPU interval.
	RENDERER_API auto SetSceneColorTimingQuerySink(
		FSceneColorTimingQuerySink Sink) -> void;

	// Development seam receiving the copy or FXAA display-output GPU interval.
	RENDERER_API auto SetPostProcessTimingQuerySink(
		FPostProcessTimingQuerySink Sink) -> void;
	RENDERER_API auto SetGBufferTimingQuerySink(
		FGBufferTimingQuerySink Sink) -> void;
	RENDERER_API auto SetGPUCullingTimingQuerySink(
		FGPUCullingTimingQuerySink Sink) -> void;
	RENDERER_API auto SetDeferredDirectionalTimingQuerySink(
		FDeferredDirectionalTimingQuerySink Sink) -> void;
	RENDERER_API auto SetVolumetricCloudTimingQuerySink(
		FVolumetricCloudTimingQuerySink Sink) -> void;
	RENDERER_API auto SetSortedTranslucencyTimingQuerySink(
		FSortedTranslucencyTimingQuerySink Sink) -> void;
	RENDERER_API auto SetGroundTruthAmbientOcclusionTimingQuerySink(
		FGroundTruthAmbientOcclusionTimingQuerySink Sink) -> void;
	RENDERER_API auto SetGroundTruthAmbientOcclusionFilterTimingQuerySink(
		FGroundTruthAmbientOcclusionFilterTimingQuerySink Sink) -> void;
	RENDERER_API auto SetGroundTruthAmbientOcclusionResolveTimingQuerySink(
		FGroundTruthAmbientOcclusionResolveTimingQuerySink Sink) -> void;
	RENDERER_API auto SetGroundTruthAmbientOcclusionFeatureTimingQuerySink(
		FGroundTruthAmbientOcclusionFeatureTimingQuerySink Sink) -> void;

	// Development seam receiving scene-linear color after optional contact
	// composition and before display mapping.
	RENDERER_API auto SetHDRSceneColorCaptureSink(
		FHDRSceneColorCaptureSink Sink) -> void;

	// Development seam receiving the completed qualification geometry buffers.
	RENDERER_API auto SetGBufferCaptureSink(FGBufferCaptureSink Sink, FGBufferDepthCaptureSink Depth = nullptr) -> void;
	RENDERER_API auto SetGBufferModelDataCaptureSink(FGBufferModelDataCaptureSink Sink) -> void;
	auto GetGBufferModelDataCaptureSink() -> FGBufferModelDataCaptureSink;
	RENDERER_API auto SetDeferredDirectionalCaptureSink(
		FDeferredDirectionalCaptureSink Sink) -> void;
	RENDERER_API auto SetGroundTruthAmbientOcclusionCaptureSink(
		FGroundTruthAmbientOcclusionCaptureSink Sink) -> void;
	// Observes an owning, pointer-free snapshot after graph execution.
	RENDERER_API auto SetSceneRenderGraphCaptureSink(
		FSceneRenderGraphCaptureSink Sink) -> void;

	// Renderer-private immutable snapshots of the current observer registrations.
	RENDERER_API auto GetRendererQualificationPolicy()
		-> FRendererQualificationPolicy;
	auto GetSceneColorTimingQuerySink() -> FSceneColorTimingQuerySink;
	auto GetPostProcessTimingQuerySink() -> FPostProcessTimingQuerySink;
	auto GetGBufferTimingQuerySink() -> FGBufferTimingQuerySink;
	auto GetGPUCullingTimingQuerySink() -> FGPUCullingTimingQuerySink;
	auto GetDeferredDirectionalTimingQuerySink()
		-> FDeferredDirectionalTimingQuerySink;
	auto GetVolumetricCloudTimingQuerySink() -> FVolumetricCloudTimingQuerySink;
	auto GetSortedTranslucencyTimingQuerySink()
		-> FSortedTranslucencyTimingQuerySink;
	auto GetGroundTruthAmbientOcclusionTimingQuerySink()
		-> FGroundTruthAmbientOcclusionTimingQuerySink;
	auto GetGroundTruthAmbientOcclusionFilterTimingQuerySink()
		-> FGroundTruthAmbientOcclusionFilterTimingQuerySink;
	auto GetGroundTruthAmbientOcclusionResolveTimingQuerySink()
		-> FGroundTruthAmbientOcclusionResolveTimingQuerySink;
	auto GetGroundTruthAmbientOcclusionFeatureTimingQuerySink()
		-> FGroundTruthAmbientOcclusionFeatureTimingQuerySink;
	auto GetHDRSceneColorCaptureSink() -> FHDRSceneColorCaptureSink;
	auto GetGBufferDepthCaptureSink() -> FGBufferDepthCaptureSink;
	auto GetGBufferCaptureSink() -> FGBufferCaptureSink;
	auto GetDeferredDirectionalCaptureSink()
		-> FDeferredDirectionalCaptureSink;
	auto GetGroundTruthAmbientOcclusionCaptureSink()
		-> FGroundTruthAmbientOcclusionCaptureSink;
	auto HasSceneRenderGraphCaptureSink() -> bool;
	RENDERER_API auto PublishSceneRenderGraphDiagnostics(
		const FRDGBuilder& Graph,
		FRDGCapture* OutCapture = nullptr) -> void;
}
