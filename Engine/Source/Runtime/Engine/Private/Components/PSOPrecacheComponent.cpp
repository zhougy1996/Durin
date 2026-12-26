#include "PSOPrecacheComponent.h"

namespace Durin
{
	FPSOPrecacheComponentData::~FPSOPrecacheComponentData() { Reset(); }

	auto FPSOPrecacheComponentData::Reset() -> void
	{
		if (!Owner.IsNull()) FMaterialPSORequestManager::Get().StopWaiting(Owner, Requests);
		Owner = {};
		Requests.clear();
		AdmissionError.clear();
		Called = false;
	}

	auto FPSOPrecacheComponentData::SetRequests(std::vector<FMaterialPSOPrecacheRequestID> IDs, FObjectKey WaitingOwner) -> void
	{
		Reset();
		Called = true;
		Requests = std::move(IDs);
		Owner = WaitingOwner;
		if (!Owner.IsNull()) FMaterialPSORequestManager::Get().WaitForRequests(Owner, Requests);
	}

	auto FPSOPrecacheComponentData::GetState() const -> EMaterialPSOPrecacheState
	{
		if (!Called) return EMaterialPSOPrecacheState::Canceled;
		if (!AdmissionError.empty()) return EMaterialPSOPrecacheState::Failed;
		return FMaterialPSORequestManager::Get().CheckRequests(Requests);
	}

	auto FPSOPrecacheComponentData::GetDiagnostic() const -> std::string
	{
		if (!AdmissionError.empty()) return AdmissionError;
		for (const auto Id : Requests)
			if (auto Error = FMaterialPSORequestManager::Get().GetDiagnostic(Id); !Error.empty()) return Error;
		return {};
	}

	auto FPSOPrecacheComponentData::CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority Priority) -> bool
	{
		return !Requests.empty()
			&& FMaterialPSORequestManager::Get().CheckRequests(Requests, Priority) == EMaterialPSOPrecacheState::Pending;
	}
}
