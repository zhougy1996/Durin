#include "Renderers/SceneRendererProfiling.h"
#include "RDG/RDG.h"
#include "DynamicRHI.h"

namespace Durin
{
	namespace RendererSamples
	{
		TRendererSampleChannel<FGPUQuerySample> SceneColor;
		TRendererSampleChannel<FGPUQuerySample> PostProcess;
		TRendererSampleChannel<FGPUQuerySample> GBuffer;
		TRendererSampleChannel<FGPUQuerySample> GPUCulling;
		TRendererSampleChannel<FGPUQuerySample> DeferredDirectional;
		TRendererSampleChannel<FGPUQuerySample> VolumetricCloud;
		TRendererSampleChannel<FGPUQuerySample> SortedTranslucency;
		TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusion;
		TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusionFilter;
		TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusionResolve;
		TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusionFeature;
		TRendererSampleChannel<FGPUQuerySample> ShadowDepth;
		TRendererSampleChannel<FCPUTimingSample> SceneGraphAuthoring;
		TRendererSampleChannel<FCPUTimingSample> SceneInitViews;
		TRendererSampleChannel<FCPUTimingSample> LocalLightGather;
		TRendererSampleChannel<FCPUTimingSample> LocalLightPack;
		TRendererSampleChannel<FGraphStatisticsSample> SceneGraphStatistics;
	}

	void FSceneColorTiming::Setup(bool bDeferred)
	{
		SceneSink = RendererSamples::SceneColor.Get();
		LightingSink = bDeferred ? RendererSamples::DeferredDirectional.Get() : nullptr;
		const bool bSample = (SceneSink || LightingSink) && ShouldSampleRHIGPUTiming();
		SceneQuery = bSample && SceneSink ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
		LightingQuery = bSample && LightingSink ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
	}

	void FSceneColorTiming::BeginSceneColor(FRHICommandListImmediate& Cmd) const
	{
		if (SceneQuery) Cmd.BeginGPUTimingQuery(SceneQuery);
	}

	void FSceneColorTiming::BeginLighting(FRHICommandListImmediate& Cmd) const
	{
		if (LightingQuery) Cmd.BeginGPUTimingQuery(LightingQuery);
	}

	void FSceneColorTiming::Finish(FRHICommandListImmediate& Cmd) const
	{
		if (LightingQuery)
		{
			Cmd.EndGPUTimingQuery(LightingQuery);
			LightingSink(LightingQuery);
		}
		if (SceneQuery)
		{
			Cmd.EndGPUTimingQuery(SceneQuery);
			SceneSink(SceneQuery);
		}
	}

	auto PublishSceneRenderGraphDiagnostics(
		const FRDGBuilder& Graph, FRDGCapture* OutCapture) -> void
	{
		if (const auto Statistics = RendererSamples::SceneGraphStatistics.Get())
			Statistics(Graph.GetStatistics(), static_cast<uint32>(Graph.GetExecutionPlan().Batches.size()));
		if (OutCapture) *OutCapture = Graph.Capture();
	}

} // namespace Durin
