#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "PSOPrecacheMaterial.h"

namespace Durin
{
	// The host selects automatic warming. Explicit requests remain independent.
	ENGINE_API auto IsComponentPSOPrecachingEnabled() -> bool;

	class DMaterialInterface;
	class DPrimitiveComponent;
	struct FComponentPSOPrecacheParams
	{
		// Borrowed only during synchronous GameThread collection/submission.
		DMaterialInterface* MaterialInterface = nullptr;
		std::vector<FPSOPrecacheVertexFactoryData> VertexFactoryDataList;
		FPSOPrecacheParams PSOPrecacheParams;
		EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium;
	};
	using FComponentPSOPrecacheParamsList = std::vector<FComponentPSOPrecacheParams>;
	// GT owns one set per component. Only delayed proxies need a wake-up.
	class FPSOPrecacheComponentData
	{
	public:
		FPSOPrecacheComponentData() = default;
		FPSOPrecacheComponentData(const FPSOPrecacheComponentData&) = delete;
		auto operator=(const FPSOPrecacheComponentData&) -> FPSOPrecacheComponentData& = delete;
		ENGINE_API auto SetRequests(std::vector<FMaterialPSOPrecacheRequestID> IDs,
			std::span<const Tasks::FTask> CompileEvents = {}, DPrimitiveComponent* WaitingComponent = nullptr) -> void;
		ENGINE_API auto Reset() -> void;
		ENGINE_API auto CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority Priority) -> bool;
		auto IsPSOPrecaching() const -> bool { return JobSet != CompletedJobSet; }
		auto IsPSOPrecacheCalled() const -> bool { return Called; }
		auto GetMaterialPSOPrecacheRequests() const -> const std::vector<FMaterialPSOPrecacheRequestID>& { return Requests; }
	private:
		uint64 JobSet = 0;
		uint64 CompletedJobSet = 0;
		EPSOPrecachePriority Priority = EPSOPrecachePriority::Low;
		std::vector<FMaterialPSOPrecacheRequestID> Requests;
		bool Called = false;
	};
}
