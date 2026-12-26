#include "PSOPrecacheComponent.h"

#include "Components/PrimitiveComponent.h"
#include "CoreGlobals.h"
#include "DObject/WeakObjectPtr.h"
#include "Tasks/Task.h"

namespace Durin
{
	auto FPSOPrecacheComponentData::Reset() -> void
	{
		CompletedJobSet = ++JobSet;
		Priority = EPSOPrecachePriority::Low;
		Requests.clear();
		Called = false;
	}

	auto FPSOPrecacheComponentData::SetRequests(std::vector<FMaterialPSOPrecacheRequestID> IDs,
		std::span<const Tasks::FTask> CompileEvents, DPrimitiveComponent* WaitingComponent) -> void
	{
		Called = true;
		Requests = std::move(IDs);
		Priority = EPSOPrecachePriority::Low;
		++JobSet;
		if (!WaitingComponent || std::ranges::all_of(CompileEvents, &Tasks::FTask::IsCompleted))
		{
			CompletedJobSet = JobSet;
			return;
		}
		Tasks::Launch("MaterialPSO.ComponentReady",
			[Weak = TWeakObjectPtr<DPrimitiveComponent>(WaitingComponent), Set = JobSet] {
				if (IsEngineExitRequested()) return;
				auto* Component = Weak.Get();
				if (!Component) return;
				auto& Data = Component->GetPSOPrecacheComponentData();
				if (Data.JobSet != Set) return;
				Data.CompletedJobSet = Set;
				Component->OnPSOPrecacheFinished();
			}, CompileEvents, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	}

	auto FPSOPrecacheComponentData::CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority NewPriority) -> bool
	{
		if (!IsPSOPrecaching()) return false;
		if (NewPriority > Priority && NewPriority < EPSOPrecachePriority::Num)
		{
			FMaterialPSORequestManager::Get().BoostPriority(Requests, NewPriority);
			Priority = NewPriority;
		}
		return true;
	}
}
