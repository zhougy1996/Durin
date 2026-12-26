#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "PSOPrecacheMaterial.h"

namespace Durin
{
	// GameThread policy for automatic component requests only. Explicit material
	// requests and draw-time resource preparation remain independent.
	// Automatic is off for editor hosts (including PIE), on for game hosts.
	enum class EComponentPSOPrecacheMode : uint8 { Automatic, Enabled, Disabled };
	ENGINE_API auto GetComponentPSOPrecacheMode() -> EComponentPSOPrecacheMode;
	// Wakes existing automatic owners; enabling takes effect on normal requests
	// rather than withdrawing already published proxies merely for warming.
	ENGINE_API auto SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode Mode) -> void;
	ENGINE_API auto IsComponentPSOPrecachingEnabled() -> bool;

	class DMaterialInterface;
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
		ENGINE_API ~FPSOPrecacheComponentData();
		FPSOPrecacheComponentData(const FPSOPrecacheComponentData&) = delete;
		auto operator=(const FPSOPrecacheComponentData&) -> FPSOPrecacheComponentData& = delete;
		ENGINE_API auto SetRequests(std::vector<FMaterialPSOPrecacheRequestID> IDs, FObjectKey WaitingOwner = {}) -> void;
		auto Reject(std::string Error) -> void { Reset(); Called = true; AdmissionError = std::move(Error); }
		ENGINE_API auto Reset() -> void;
		ENGINE_API auto GetState() const -> EMaterialPSOPrecacheState;
		ENGINE_API auto GetDiagnostic() const -> std::string;
		ENGINE_API auto CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority Priority) -> bool;
		auto IsPSOPrecaching() const -> bool { return GetState() == EMaterialPSOPrecacheState::Pending; }
		auto IsReadyForProxyCreation() const -> bool { return GetState() == EMaterialPSOPrecacheState::Ready; }
		auto IsPSOPrecacheCalled() const -> bool { return Called; }
		auto GetMaterialPSOPrecacheRequests() const -> std::span<const FMaterialPSOPrecacheRequestID> { return Requests; }
	private:
		FObjectKey Owner;
		std::vector<FMaterialPSOPrecacheRequestID> Requests;
		std::string AdmissionError;
		bool Called = false;
	};
}
