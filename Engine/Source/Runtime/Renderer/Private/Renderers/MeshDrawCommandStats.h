#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassTypes.h"
#include "RendererAPI.h"
#include "InstanceCullingCapture.h"
#include "RHIGPUReadback.h"
#include "RHIResources.h"

namespace Durin::RendererPrivate { class FMeshDrawCommandStatsManager; }

namespace Durin
{
	class FRDGBuilder;
	class FRDGPassHandle;
	struct FInstanceCullingDrawParams;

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

		RENDERER_API auto QueueDrawRDGIndirectArgsReadback(FRDGBuilder& Graph, EMeshPipelinePass Pass,
			const FInstanceCullingDrawParams& Draw, FRDGPassHandle DrawPass,
			TMoveOnlyFunction<FGPUCullingVisibilityQuery::FInput()> Observe) -> std::shared_ptr<const FGPUCullingVisibilityQuery>;
	private:
		auto GetPassStats(EMeshPipelinePass Pass) -> FMeshDrawCommandPassStats&
		{ if (!PassData) PassData.emplace(); return PassData->try_emplace(Pass).first->second; }
		FRequest Request;
		std::optional<std::map<EMeshPipelinePass, FMeshDrawCommandPassStats>> PassData;
	};
}
