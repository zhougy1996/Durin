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

	RENDERER_API auto PublishSceneRenderGraphDiagnostics(
		const FRDGBuilder& Graph,
		FRDGCapture* OutCapture = nullptr) -> void;
}
