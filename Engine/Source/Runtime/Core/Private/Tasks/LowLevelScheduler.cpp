#include "LowLevelScheduler.h"

#include "BackgroundThreadPriority.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "LocalTaskQueue.h"
#include "Misc/AssertionMacros.h"
#include "Misc/StartupFailure.h"
#include "TaskDelivery.h"
#include "Threading/Oversubscription.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"

namespace Durin::LowLevelTasks
{
	static thread_local bool BlockingAllowed = true;

	Private::FOversubscriptionAllowedScope::FOversubscriptionAllowedScope(bool Value) : Previous(std::exchange(BlockingAllowed, Value)) {}
	Private::FOversubscriptionAllowedScope::~FOversubscriptionAllowedScope() { BlockingAllowed = Previous; }
	FOversubscriptionScope::FOversubscriptionScope(bool Condition) : Active(Condition && FScheduler::BeginBlocking()) {}
	FOversubscriptionScope::~FOversubscriptionScope() { if (Active) FScheduler::EndBlocking(); }

	struct FScheduler::FWorker final : FRunnable
	{
		FWorker(size_t InIndex, bool bInBackground, bool bInStandby)
			: Index(InIndex), Background(bInBackground), Standby(bInStandby) {}
		auto Run() -> uint32 override
		{
			CurrentWorker = this;
			FScheduler::Get().Run(*this);
			CurrentWorker = nullptr;
			return 0;
		}
		const size_t Index;
		const bool Background;
		const bool Standby;
		FLocalTaskQueue Queue;
		std::unique_ptr<FRunnableThread> Thread;
	};

	thread_local FScheduler::FWorker* FScheduler::CurrentWorker = nullptr;

	FScheduler::FScheduler() = default;
	FScheduler::~FScheduler() { StopWorkers(); }

	auto FScheduler::StartWorkers(uint32 Foreground, uint32 Background, float Ratio) -> bool
	{
		check(GetNumWorkers() == 0 && Workers.empty() && Queued.load() == 0);
		// Validate both groups before allocating any workers.
		const double Scale = std::max(1.0, static_cast<double>(Ratio));
		if (Foreground > std::numeric_limits<uint32>::max() - Background || !std::isfinite(Ratio)
			|| std::ceil(std::max(Foreground, Background) * Scale) >= std::numeric_limits<uint32>::max())
			return false;
		GameProducerId = GIsGameThreadIdInitialized ? GGameThreadId : 0;
		for (size_t Index = 0; Index < Groups.size(); ++Index)
		{
			auto& Group = Groups[Index];
			Group.First = Workers.size();
			Group.Base = Index ? Background : Foreground;
			Group.Capacity = static_cast<uint32>(std::ceil(Group.Base * Scale));
			for (uint32 I = 0; I < Group.Capacity; ++I)
				Workers.emplace_back(std::make_unique<FWorker>(Workers.size(), Index != 0, I >= Group.Base));
		}
		ActiveWorkers.store(Foreground + Background, std::memory_order_relaxed);
		for (auto& Group : Groups)
			while (Group.Created < Group.Base)
				CreateNext(Group);
		return true;
	}

	auto FScheduler::CreateNext(FGroup& Group) -> void
	{
		auto& Worker = Workers[Group.First + Group.Created];
		const auto Name = std::string(Worker->Background ? "BackgroundWorker-" : "ForegroundWorker-")
			+ (Worker->Standby ? "Standby-" : "") + std::to_string(Worker->Index);
		Worker->Thread.reset(FRunnableThread::Create(Worker.get(), Name.c_str(), 0,
			EThreadPriority::Normal, EThreadRole::WorkerThread));
		if (!Worker->Thread && !Worker->Standby)
			ExitOnStartupFailure(Name.c_str(), "Failed to create the task worker thread.");
		requiref(Worker->Thread, "Failed to create standby task worker '{}'.", Name);
		++Group.Created;
	}

	auto FScheduler::StopWorkers() -> void
	{
		if (ActiveWorkers.exchange(0, std::memory_order_relaxed) == 0) return;
		for (auto& Group : Groups)
		{
			std::lock_guard Lock(Group.Creation);
			Group.StandbyEpoch.fetch_add(1);
			Group.StandbyEpoch.notify_all();
			Group.Epoch.fetch_add(1, std::memory_order_release);
			Group.Epoch.notify_all();
		}
		for (auto& Worker : Workers)
			if (Worker->Thread) Worker->Thread->WaitForCompletion();
		Workers.clear();
		check(Queued.load() == 0);
		for (auto& Group : Groups)
		{
			check(Group.Blocked.load() == 0 && Group.Idle.load() == 0);
			Group.Created = 0;
			Group.ActiveStandbys = 0;
		}
	}

	auto FScheduler::BeginBlocking() -> bool
	{
		if (!CurrentWorker || !BlockingAllowed) return false;
		auto& Scheduler = Get();
		auto& Group = Scheduler.Groups[CurrentWorker->Background];
		if (Group.Capacity == Group.Base || Scheduler.GetNumWorkers() == 0) return false;
		++Group.Blocked;
		Group.StandbyEpoch.fetch_add(1);
		Group.StandbyEpoch.notify_all();
		Scheduler.NotifyGroup(Group);
		return true;
	}

	auto FScheduler::EndBlocking() -> void
	{
		auto& Group = Get().Groups[CurrentWorker->Background];
		--Group.Blocked;
		Group.Epoch.fetch_add(1, std::memory_order_release);
		Group.Epoch.notify_all();
	}

	auto FScheduler::FGroup::Wake() -> void
	{
		Epoch.fetch_add(1, std::memory_order_release);
		Epoch.notify_one();
	}

	auto FScheduler::NotifyGroup(FGroup& Group) -> bool
	{
		const bool HadWaiter = Group.Idle.load() != 0;
		Group.Wake();
		if (HadWaiter || !Group.Blocked.load()) return HadWaiter;

		Private::FOversubscriptionAllowedScope NoRecursiveCreation(false);
		std::lock_guard Lock(Group.Creation);
		if (GetNumWorkers() != 0 && Group.Created < Group.Capacity && Group.Created - Group.Base < Group.Blocked.load())
		{
			CreateNext(Group);
			return true;
		}
		return false;
	}

	auto FScheduler::LaunchInternal(FTask& Task, bool bWakeWorker) -> void
	{
		const bool bWorker = CurrentWorker != nullptr;
		const bool bGame = !bWorker && GameProducerId != 0 && FPlatformLTS::GetCurrentThreadId() == GameProducerId;
		const auto Priority = static_cast<size_t>(Task.GetPriority());
		const bool Background = Priority >= FLocalTaskQueue::ForegroundLanes;
		bWakeWorker |= !bWorker || CurrentWorker->Standby || (Background && !CurrentWorker->Background);
		auto* Local = bGame ? &GameQueue : !bWakeWorker ? &CurrentWorker->Queue : nullptr;
		Queued.fetch_add(1, std::memory_order_release);
		if (!Local || !Local->TryEnqueue(&Task, Priority)) GlobalQueue[Priority].Push(&Task);
		if (bWakeWorker)
		{
			if (Background || !NotifyGroup(Groups[0])) NotifyGroup(Groups[1]);
		}
	}

	auto FScheduler::Take(FWorker& Worker) -> FTask*
	{
		if (!Queued.load(std::memory_order_acquire)) return nullptr;
		const auto Limit = FLocalTaskQueue::LaneCount(Worker.Background);
		for (size_t Lane = 0; Lane < Limit; ++Lane)
		{
			if (auto* Task = Worker.Queue.Dequeue(Lane)) return Task;
			if (auto* Task = GameQueue.StealLocal(Lane)) return Task;
			if (auto* Task = GlobalQueue[Lane].Pop()) return Task;
		}
		for (size_t Offset = 1; Offset < Workers.size(); ++Offset)
		{
			auto& Victim = Workers[(Worker.Index + Offset) % Workers.size()]->Queue;
			if (auto* Task = Victim.Steal(Worker.Background)) return Task;
		}
		return nullptr;
	}

	auto FScheduler::FGroup::UpdateStandby(bool Active) -> bool
	{
		const auto Demand = Blocked.load();
		auto Count = ActiveStandbys.load();
		while (Active ? Count > Demand : Count < Demand)
		{
			if (ActiveStandbys.compare_exchange_weak(Count, Active ? Count - 1 : Count + 1))
				return !Active;
		}
		return Active;
	}

	auto FScheduler::Run(FWorker& Worker) -> void
	{
		auto& Group = Groups[Worker.Background];
		bool ActiveStandby = false;
		for (;;)
		{
			const auto Observed = Group.Epoch.load(std::memory_order_acquire);
			if (Worker.Standby && GetNumWorkers() != 0)
			{
				const auto StandbyObserved = Group.StandbyEpoch.load();
				ActiveStandby = Group.UpdateStandby(ActiveStandby);
				if (!ActiveStandby && GetNumWorkers() != 0)
				{
					Group.StandbyEpoch.wait(StandbyObserved);
					continue;
				}
			}
			if (auto* Task = Take(Worker))
			{
				if (Queued.fetch_sub(1, std::memory_order_relaxed) > 1 && !NotifyGroup(Group) && !Worker.Background)
					NotifyGroup(Groups[1]);
				FBackgroundThreadPriority Priority(Task->GetPriority() >= Tasks::ETaskPriority::BackgroundHigh);
				FTaskDelivery::Execute(*Task);
				continue;
			}
			if (GetNumWorkers() == 0) return;
			++Group.Idle;
			Group.Epoch.wait(Observed, std::memory_order_relaxed);
			--Group.Idle;
		}
	}
}
