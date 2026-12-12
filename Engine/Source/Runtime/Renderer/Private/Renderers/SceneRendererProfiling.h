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
	enum class EWaterVolumeReadback : uint8 { None, ViewTransmission, BedTransmission, RefractionOffset, SurfaceNormal, MouthSurface };

	struct FRendererComparisonSettings
	{
		bool bForceClusteredLocalLights = false;
		bool bForceFragmentVolumetricCloud = false;
		bool bDisableWaterReflections = false;
	};

	// The renderer snapshots these independent test inputs together at submission.
	struct FRendererQualificationPolicy
	{
		FRendererComparisonSettings Comparison;
		EWaterVolumeReadback WaterVolumeReadback = EWaterVolumeReadback::None;
		// Invoked synchronously after draw admission. The plan is borrowed only for this call.
		std::function<void(const FSceneRenderPlan&)> ObserveAdmittedDraws;
	};

	// Installs one render-thread qualification policy for the lexical duration
	// of a test/tool submission. The pipeline snapshots it for each view.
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
