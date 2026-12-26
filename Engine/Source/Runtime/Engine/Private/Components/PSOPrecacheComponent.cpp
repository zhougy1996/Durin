#include "PSOPrecacheComponent.h"

#include "Components/PrimitiveComponent.h"
#include "CoreGlobals.h"
#include "DObject/WeakObjectPtr.h"
#include "Tasks/Task.h"

namespace Durin
{
	auto FPSOPrecacheComponentData::Reset() -> void
	{
		++JobSet;
		Requests.clear();
		Called = false;
	}

	auto FPSOPrecacheComponentData::SetRequests(std::vector<FMaterialPSOPrecacheRequestID> IDs, DPrimitiveComponent* WaitingComponent) -> void
	{
		Reset();
		Called = true;
		Requests = std::move(IDs);
		if (!WaitingComponent || Requests.empty()) return;
		const auto Dependencies = FMaterialPSORequestManager::Get().GetCompletionTasks(Requests);
		if (Dependencies.empty()) return;
		Tasks::Launch("MaterialPSO.ComponentReady",
			[Weak = TWeakObjectPtr<DPrimitiveComponent>(WaitingComponent), Set = JobSet] {
				if (IsEngineExitRequested()) return;
				auto* Component = Weak.Get();
				if (Component && Component->GetPSOPrecacheComponentData().JobSet == Set)
					Component->OnPSOPrecacheFinished();
			}, Dependencies, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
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
