#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RendererAPI.h"
#include "InstanceCullingCapture.h"
#include "RHICommandList.h"
#include "RDG/RDGBufferTransfer.h"

namespace Durin::RendererPrivate { class FMeshDrawCommandStatsManager; }

namespace Durin
{
	// Optional observation only. Rendering never consumes this asynchronous result.
	class RENDERER_API FGPUCullingVisibilityQuery final
	{
	public:
		struct FInput
		{
			uint32 Candidates = 0;
			std::span<const FRHIDrawIndexedIndirectArguments> Arguments;
		};
		FGPUCullingVisibilityQuery() = default;
		FGPUCullingVisibilityQuery(uint32 Candidates,
			std::span<const FRHIDrawIndexedIndirectArguments> ExpectedArguments);
		auto GetState() const -> ERHIGPUReadbackState;
		auto GetCounts() const -> std::optional<FGPUCullingVisibilityCounts>;
	private:
		friend class RendererPrivate::FMeshDrawCommandStatsManager;
		friend struct FGPUCullingVisibilityQueryTestAccess;
		auto ResolveLocked() const -> void;
		uint32 CandidateCount = 0;
		std::vector<FRHIDrawIndexedIndirectArguments> Expected;
		mutable FRHIGPUBufferReadback Readback;
		mutable std::mutex Mutex;
		mutable ERHIGPUReadbackState State = ERHIGPUReadbackState::Pending;
		mutable std::optional<FGPUCullingVisibilityCounts> Counts;
	};

}

namespace Durin::RendererPrivate
{
	struct FVisibleMeshDrawCommandStatsData
	{
		bool bSpline = false;
		uint32 NumSourceDraws = 0, NativeSubmissions = 0;
		bool bSucceeded = false, bIndirect = false;
	};
	struct FMeshDrawCommandPassStats
	{
		std::vector<FVisibleMeshDrawCommandStatsData> DrawData;
		std::shared_ptr<const FGPUCullingVisibilityQuery> GPUVisibility;
		auto Record(bool bSpline, uint32 Count, bool Success, uint32 NativeCalls, bool Indirect) -> void
		{ DrawData.push_back({bSpline, Count, NativeCalls, Success, Indirect}); }
	};
	// One render invocation owns CPU/GPU requests and pass results. Output handles
	// retain immutable observations after the command-local manager is destroyed.
	class FMeshDrawCommandStatsManager
	{
	public:
		struct FRequest { bool bDrawStats = false; bool bGPUVisibility = false; };
		FMeshDrawCommandStatsManager() = default;
		explicit FMeshDrawCommandStatsManager(FRequest InRequest) : Request(InRequest) {}
		auto CollectStats() const -> bool { return Request.bDrawStats; }
		auto CollectGPUVisibilityStats() const -> bool { return Request.bGPUVisibility; }
		auto CreatePassStats(EMeshPipelinePass Pass) -> FMeshDrawCommandPassStats*
		{ return CollectStats() ? &GetPassStats(Pass) : nullptr; }

		template<typename TObserve>
		auto QueueDrawRDGIndirectArgsReadback(FRDGBuilder& Graph, EMeshPipelinePass Pass,
			const FInstanceCullingDrawParams& Draw, FRDGPassHandle DrawPass,
			TObserve Observe) -> std::shared_ptr<const FGPUCullingVisibilityQuery>
		{
			if (!CollectGPUVisibilityStats()) return {};
			auto& Statistics = GetPassStats(Pass);
			require(!Statistics.GPUVisibility);
			auto Query = std::make_shared<FGPUCullingVisibilityQuery>();
			Statistics.GPUVisibility = Query;
			using P = FRDGBufferReadbackParameters;
			auto Parameters = Graph.AllocParameters<P>();
			Parameters->Source = RDGCopySource(Draw.DrawIndirectArgsBuffer);
			const auto ReadbackPass = Graph.AddPass(RDG_EVENT_NAME("MeshDrawCommandStats.Readback"), ERDGPassType::Copy, Parameters,
				[Query, &Result = Draw.Result, Observe = std::move(Observe)](FRHICommandListImmediate& Commands, const P& Parameters) {
					const auto Input = Observe();
					if (!Input.Candidates) { Query->Readback.Cancel(); return; }
					const auto Range = Result.IndirectArgs;
					require(Input.Arguments.size_bytes() == Range.Size);
					Query->CandidateCount = Input.Candidates;
					Query->Expected.assign(Input.Arguments.begin(), Input.Arguments.end());
					const auto Source = RDGCopySource({Parameters.Source.Binding.GetBuffer(), Range.Offset, Range.Size});
					EnqueueRDGBufferReadback(Commands, Source, Query->Readback);
				});
			Graph.AddPassDependency(DrawPass, ReadbackPass);
			Graph.MarkPassRoot(ReadbackPass, "Explicit mesh draw statistics observer");
			return Query;
		}
	private:
		auto GetPassStats(EMeshPipelinePass Pass) -> FMeshDrawCommandPassStats&
		{ if (!PassData) PassData.emplace(); return PassData->try_emplace(Pass).first->second; }
		FRequest Request;
		std::optional<std::map<EMeshPipelinePass, FMeshDrawCommandPassStats>> PassData;
	};
}
