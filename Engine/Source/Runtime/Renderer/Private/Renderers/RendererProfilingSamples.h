#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "RHIResources.h"

namespace Durin
{
	struct FRDGStatistics;
	class FRHICommandListImmediate;

	// Recording workers snapshot the callback. Finish submitted work before releasing its destination.
	template<typename Callback>
	class TRendererSampleChannel
	{
	public:
		class FSubscription
		{
		public:
			FSubscription(TRendererSampleChannel& InChannel, Callback Sample)
				: Channel(Sample ? &InChannel : nullptr)
			{
				if (Channel)
				{
					Callback Empty = nullptr;
					const bool bRegistered = Channel->Current.compare_exchange_strong(Empty, Sample);
					require(bRegistered);
				}
			}
			FSubscription(const FSubscription&) = delete;
			auto operator=(const FSubscription&) -> FSubscription& = delete;
			~FSubscription() { Stop(); }
			void Stop()
			{
				if (Channel)
				{
					Channel->Current.store(nullptr, std::memory_order_release);
					Channel = nullptr;
				}
			}
		private:
			TRendererSampleChannel* Channel;
		};

		[[nodiscard]] auto Observe(Callback Sample) -> FSubscription { return FSubscription(*this, Sample); }
		auto Get() const -> Callback { return Current.load(std::memory_order_acquire); }
	private:
		std::atomic<Callback> Current{nullptr};
	};

	using FGPUQuerySample = void (*)(const FGPUTimingQueryRHIRef&);
	using FCPUTimingSample = void (*)(uint64 Nanoseconds);
	using FGraphStatisticsSample = void (*)(const FRDGStatistics&, uint32 SubmissionBatches);

	// One scene color interval per view, including sky and optional deferred lighting.
	class FSceneColorTiming final
	{
	public:
		void Setup(bool bDeferred);
		void BeginSceneColor(FRHICommandListImmediate& Cmd) const;
		void BeginLighting(FRHICommandListImmediate& Cmd) const;
		void Finish(FRHICommandListImmediate& Cmd) const;

	private:
		FGPUQuerySample SceneSink = nullptr;
		FGPUQuerySample LightingSink = nullptr;
		FGPUTimingQueryRHIRef SceneQuery, LightingQuery;
	};

	namespace RendererSamples
	{
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> SceneColor;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> PostProcess;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> GBuffer;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> GPUCulling;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> DeferredDirectional;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> VolumetricCloud;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> SortedTranslucency;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusion;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusionFilter;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusionResolve;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> GroundTruthAmbientOcclusionFeature;
		extern RENDERER_API TRendererSampleChannel<FGPUQuerySample> ShadowDepth;
		extern RENDERER_API TRendererSampleChannel<FCPUTimingSample> SceneGraphAuthoring;
		extern RENDERER_API TRendererSampleChannel<FCPUTimingSample> SceneInitViews;
		extern RENDERER_API TRendererSampleChannel<FCPUTimingSample> LocalLightGather;
		extern RENDERER_API TRendererSampleChannel<FCPUTimingSample> LocalLightPack;
		extern RENDERER_API TRendererSampleChannel<FGraphStatisticsSample> SceneGraphStatistics;
	}
}
