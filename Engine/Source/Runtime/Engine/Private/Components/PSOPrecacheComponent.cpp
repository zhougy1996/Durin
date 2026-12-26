#include "PSOPrecacheComponent.h"

namespace Durin
{
	FPSOPrecacheComponentData::~FPSOPrecacheComponentData() { Reset(); }

	auto FPSOPrecacheComponentData::Reset() -> void
	{
		if (!Owner.IsNull()) FMaterialPSORequestManager::Get().StopWaiting(Owner, Requests);
		Owner = {};
		Requests.clear();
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

	auto FPSOPrecacheComponentData::IsPSOPrecaching() const -> bool
	{
		return !Requests.empty() && FMaterialPSORequestManager::Get().CheckRequests(Requests);
	}

	auto FPSOPrecacheComponentData::CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority Priority) -> bool
	{
		return !Requests.empty()
			&& FMaterialPSORequestManager::Get().CheckRequests(Requests, Priority);
	}
}
