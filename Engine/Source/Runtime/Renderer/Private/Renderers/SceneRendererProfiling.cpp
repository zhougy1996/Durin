#include "Renderers/SceneRendererProfiling.h"
#include "RDG/RDG.h"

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
		TRendererSampleChannel<FAllocationSample> LocalLightAllocation;
		TRendererSampleChannel<FGraphStatisticsSample> SceneGraphStatistics;
	}

	auto PublishSceneRenderGraphDiagnostics(
		const FRDGBuilder& Graph, FRDGCapture* OutCapture) -> void
	{
		if (const auto Statistics = RendererSamples::SceneGraphStatistics.Get())
			Statistics(Graph.GetStatistics(), static_cast<uint32>(Graph.GetExecutionPlan().Batches.size()));
		if (OutCapture) *OutCapture = Graph.Capture();
	}

} // namespace Durin
