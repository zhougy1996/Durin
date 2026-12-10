#include "Renderers/SceneRendererProfiling.h"
#include "RDG/RDG.h"
#include "RenderPipelineCreation.h"

namespace Durin
{
	namespace
	{
		thread_local FRendererQualificationPolicy GRendererQualificationPolicy;
		std::atomic<FSceneColorTimingQuerySink> GSceneColorTimingQuerySink = nullptr;
		std::atomic<FPostProcessTimingQuerySink> GPostProcessTimingQuerySink = nullptr;
		std::atomic<FGBufferTimingQuerySink> GGBufferTimingQuerySink = nullptr;
		std::atomic<FGPUCullingTimingQuerySink> GGPUCullingTimingQuerySink = nullptr;
		std::atomic<FDeferredDirectionalTimingQuerySink> GDeferredDirectionalTimingQuerySink = nullptr;
		std::atomic<FVolumetricCloudTimingQuerySink> GVolumetricCloudTimingQuerySink = nullptr;
		std::atomic<FSortedTranslucencyTimingQuerySink> GSortedTranslucencyTimingQuerySink = nullptr;
		std::atomic<FGroundTruthAmbientOcclusionTimingQuerySink> GGroundTruthAmbientOcclusionTimingQuerySink = nullptr;
		std::atomic<FGroundTruthAmbientOcclusionFilterTimingQuerySink> GGroundTruthAmbientOcclusionFilterTimingQuerySink = nullptr;
		std::atomic<FGroundTruthAmbientOcclusionResolveTimingQuerySink> GGroundTruthAmbientOcclusionResolveTimingQuerySink = nullptr;
		std::atomic<FGroundTruthAmbientOcclusionFeatureTimingQuerySink> GGroundTruthAmbientOcclusionFeatureTimingQuerySink = nullptr;
		std::atomic<FHDRSceneColorCaptureSink> GHDRSceneColorCaptureSink = nullptr;
		std::atomic<FGBufferDepthCaptureSink> GGBufferDepthCaptureSink = nullptr;
		std::atomic<FGBufferCaptureSink> GGBufferCaptureSink = nullptr;
		std::atomic<FGBufferModelDataCaptureSink> GGBufferModelDataCaptureSink = nullptr;
		std::atomic<FDeferredDirectionalCaptureSink> GDeferredDirectionalCaptureSink = nullptr;
		std::atomic<FGroundTruthAmbientOcclusionCaptureSink> GGroundTruthAmbientOcclusionCaptureSink = nullptr;
		std::atomic<FSceneRenderGraphCaptureSink> GSceneRenderGraphCaptureSink = nullptr;
		std::atomic<FSceneGraphStatisticsSink> GSceneGraphStatisticsSink = nullptr;
		std::atomic<FSceneGraphAuthoringTimingSink> GSceneGraphAuthoringTimingSink = nullptr;
		std::atomic<FSceneGraphAuthoringTimingSink> GSceneInitViewsTimingSink = nullptr;
	}

	auto FRendererQualificationPolicy::ApplyPreparationPending(EScenePreparationPending Feature) const -> bool
	{
		if (PendingFeature != Feature) return false;
		FRenderPipelinePreparationBatch::MarkResourcePending();
		return true;
	}

	FScopedRendererQualificationPolicy::FScopedRendererQualificationPolicy(
		FRendererQualificationPolicy Policy)
		: Previous(GRendererQualificationPolicy)
	{
		GRendererQualificationPolicy = Policy;
	}

	FScopedRendererQualificationPolicy::~FScopedRendererQualificationPolicy()
	{
		GRendererQualificationPolicy = Previous;
	}

	auto GetRendererQualificationPolicy() -> FRendererQualificationPolicy
	{
		return GRendererQualificationPolicy;
	}
	auto SetSceneColorTimingQuerySink(FSceneColorTimingQuerySink Sink) -> void
	{
		GSceneColorTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto SetPostProcessTimingQuerySink(FPostProcessTimingQuerySink Sink) -> void
	{
		GPostProcessTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto SetGBufferTimingQuerySink(FGBufferTimingQuerySink Sink) -> void
	{
		GGBufferTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto SetGPUCullingTimingQuerySink(FGPUCullingTimingQuerySink Sink) -> void
	{
		GGPUCullingTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto SetDeferredDirectionalTimingQuerySink(
		FDeferredDirectionalTimingQuerySink Sink
	) -> void
	{
		GDeferredDirectionalTimingQuerySink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetVolumetricCloudTimingQuerySink(
		FVolumetricCloudTimingQuerySink Sink
	) -> void
	{
		GVolumetricCloudTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto SetSortedTranslucencyTimingQuerySink(
		FSortedTranslucencyTimingQuerySink Sink
	) -> void
	{
		GSortedTranslucencyTimingQuerySink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetGroundTruthAmbientOcclusionTimingQuerySink(
		FGroundTruthAmbientOcclusionTimingQuerySink Sink
	) -> void
	{
		GGroundTruthAmbientOcclusionTimingQuerySink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetGroundTruthAmbientOcclusionFilterTimingQuerySink(
		FGroundTruthAmbientOcclusionFilterTimingQuerySink Sink
	) -> void
	{
		GGroundTruthAmbientOcclusionFilterTimingQuerySink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetGroundTruthAmbientOcclusionResolveTimingQuerySink(
		FGroundTruthAmbientOcclusionResolveTimingQuerySink Sink
	) -> void
	{
		GGroundTruthAmbientOcclusionResolveTimingQuerySink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetGroundTruthAmbientOcclusionFeatureTimingQuerySink(
		FGroundTruthAmbientOcclusionFeatureTimingQuerySink Sink
	) -> void
	{
		GGroundTruthAmbientOcclusionFeatureTimingQuerySink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetHDRSceneColorCaptureSink(FHDRSceneColorCaptureSink Sink) -> void
	{
		GHDRSceneColorCaptureSink.store(Sink, std::memory_order_release);
	}

	auto SetGBufferCaptureSink(FGBufferCaptureSink Sink, FGBufferDepthCaptureSink Depth) -> void
	{
		GGBufferDepthCaptureSink.store(Depth, std::memory_order_release);
		GGBufferCaptureSink.store(Sink, std::memory_order_release);
	}

	auto SetGBufferModelDataCaptureSink(FGBufferModelDataCaptureSink Sink) -> void
	{
		GGBufferModelDataCaptureSink.store(Sink, std::memory_order_release);
	}
	auto GetGBufferModelDataCaptureSink() -> FGBufferModelDataCaptureSink
	{
		return GGBufferModelDataCaptureSink.load(std::memory_order_acquire);
	}

	auto SetDeferredDirectionalCaptureSink(
		FDeferredDirectionalCaptureSink Sink
	) -> void
	{
		GDeferredDirectionalCaptureSink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetGroundTruthAmbientOcclusionCaptureSink(
		FGroundTruthAmbientOcclusionCaptureSink Sink
	) -> void
	{
		GGroundTruthAmbientOcclusionCaptureSink.store(
			Sink, std::memory_order_release
		);
	}

	auto SetSceneRenderGraphCaptureSink(FSceneRenderGraphCaptureSink Sink) -> void
	{
		GSceneRenderGraphCaptureSink.store(Sink, std::memory_order_release);
	}

	void SetSceneGraphStatisticsSink(FSceneGraphStatisticsSink Sink)
	{
		GSceneGraphStatisticsSink.store(Sink, std::memory_order_release);
	}

	auto SetSceneGraphAuthoringTimingSink(FSceneGraphAuthoringTimingSink Sink) -> void
	{
		GSceneGraphAuthoringTimingSink.store(Sink, std::memory_order_release);
	}
	auto GetSceneGraphAuthoringTimingSink() -> FSceneGraphAuthoringTimingSink
	{
		return GSceneGraphAuthoringTimingSink.load(std::memory_order_acquire);
	}

	auto SetSceneInitViewsTimingSink(FSceneGraphAuthoringTimingSink Sink) -> void
	{
		GSceneInitViewsTimingSink.store(Sink, std::memory_order_release);
	}

	auto GetSceneInitViewsTimingSink() -> FSceneGraphAuthoringTimingSink
	{
		return GSceneInitViewsTimingSink.load(std::memory_order_acquire);
	}

	auto HasSceneRenderGraphCaptureSink() -> bool
	{
		return GSceneRenderGraphCaptureSink.load(std::memory_order_acquire) != nullptr;
	}

	auto PublishSceneRenderGraphDiagnostics(
		const FRDGBuilder& Graph, FRDGCapture* OutCapture) -> void
	{
		if (const auto Statistics = GSceneGraphStatisticsSink.load(std::memory_order_acquire))
			Statistics(Graph.GetStatistics(), static_cast<uint32>(Graph.GetExecutionPlan().Batches.size()));
		const auto Sink =
			GSceneRenderGraphCaptureSink.load(std::memory_order_acquire);
		if (!Graph.IsCaptureEnabled() || (Sink == nullptr && OutCapture == nullptr)) return;
		FRDGCapture Capture = Graph.Capture();
		if (Sink != nullptr) Sink(Capture);
		if (OutCapture != nullptr) *OutCapture = std::move(Capture);
	}

#define DURIN_DEFINE_SINK_GETTER(Name, Type, Storage) \
	auto Name() -> Type { return Storage.load(std::memory_order_acquire); }
	DURIN_DEFINE_SINK_GETTER(GetSceneColorTimingQuerySink,
		FSceneColorTimingQuerySink, GSceneColorTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetPostProcessTimingQuerySink,
		FPostProcessTimingQuerySink, GPostProcessTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetGBufferTimingQuerySink,
		FGBufferTimingQuerySink, GGBufferTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetGPUCullingTimingQuerySink,
		FGPUCullingTimingQuerySink, GGPUCullingTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetDeferredDirectionalTimingQuerySink,
		FDeferredDirectionalTimingQuerySink, GDeferredDirectionalTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetVolumetricCloudTimingQuerySink,
		FVolumetricCloudTimingQuerySink, GVolumetricCloudTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetSortedTranslucencyTimingQuerySink,
		FSortedTranslucencyTimingQuerySink, GSortedTranslucencyTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetGroundTruthAmbientOcclusionTimingQuerySink,
		FGroundTruthAmbientOcclusionTimingQuerySink,
		GGroundTruthAmbientOcclusionTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetGroundTruthAmbientOcclusionFilterTimingQuerySink,
		FGroundTruthAmbientOcclusionFilterTimingQuerySink,
		GGroundTruthAmbientOcclusionFilterTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetGroundTruthAmbientOcclusionResolveTimingQuerySink,
		FGroundTruthAmbientOcclusionResolveTimingQuerySink,
		GGroundTruthAmbientOcclusionResolveTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetGroundTruthAmbientOcclusionFeatureTimingQuerySink,
		FGroundTruthAmbientOcclusionFeatureTimingQuerySink,
		GGroundTruthAmbientOcclusionFeatureTimingQuerySink)
	DURIN_DEFINE_SINK_GETTER(GetHDRSceneColorCaptureSink,
		FHDRSceneColorCaptureSink, GHDRSceneColorCaptureSink)
	DURIN_DEFINE_SINK_GETTER(GetGBufferDepthCaptureSink, FGBufferDepthCaptureSink, GGBufferDepthCaptureSink)
	DURIN_DEFINE_SINK_GETTER(GetGBufferCaptureSink,
		FGBufferCaptureSink, GGBufferCaptureSink)
	DURIN_DEFINE_SINK_GETTER(GetDeferredDirectionalCaptureSink,
		FDeferredDirectionalCaptureSink, GDeferredDirectionalCaptureSink)
	DURIN_DEFINE_SINK_GETTER(GetGroundTruthAmbientOcclusionCaptureSink,
		FGroundTruthAmbientOcclusionCaptureSink,
		GGroundTruthAmbientOcclusionCaptureSink)
#undef DURIN_DEFINE_SINK_GETTER

} // namespace Durin
