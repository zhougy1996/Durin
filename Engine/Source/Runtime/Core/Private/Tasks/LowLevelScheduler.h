#pragma once

#include "GlobalTaskQueue.h"
#include "LocalTaskQueue.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CoreStd.h"
#include "Tasks/Private/LowLevelTask.h"
#include "Tasks/TaskPriority.h"

namespace Durin::LowLevelTasks
{
	class FScheduler final
	{
	public:
		static auto Get() -> FScheduler&
		{
			static FScheduler Singleton;
			return Singleton;
		}

		auto GetNumWorkers() const -> uint32 { return ActiveWorkers.load(std::memory_order_relaxed); }
		// Base counts remain stable through shutdown, including after the workers have joined.
		auto GetNumForegroundWorkers() const -> uint32 { return Groups[0].Base; }
		auto GetNumBackgroundWorkers() const -> uint32 { return Groups[1].Base; }

		auto CheckWorkerPriority(Tasks::ETaskPriority Priority) const -> void
		{
			requiref(Priority < Tasks::ETaskPriority::BackgroundHigh || GetNumBackgroundWorkers() != 0,
				"Background priority requires a background Worker group.");
		}

		auto GetNumQueuedTasks() const -> uint32 { return Queued.load(std::memory_order_relaxed); }

		auto StartWorkers(uint32 Foreground, uint32 Background, float Ratio) -> bool;
		auto StopWorkers() -> void;
		static auto BeginBlocking() -> bool;
		static auto EndBlocking() -> void;

		auto TryLaunch(FTask& Task, bool bWakeWorker = true) -> bool
		{
			if (!Task.TryPrepareLaunch()) return false;
			LaunchInternal(Task, bWakeWorker);
			return true;
		}

	private:
		FScheduler();
		~FScheduler();

		struct FGroup
		{
			uint32 Base = 0, Capacity = 0, Created = 0;
			size_t First = 0;
			std::mutex Creation;
			std::atomic<uint32> Blocked{}, ActiveStandbys{}, Idle{};
			std::atomic<uint64> Epoch{}, StandbyEpoch{};

			// A standby blocked inside a delivery still owns its active slot. Any
			// other standby can return a surplus slot after finishing its delivery.
			auto UpdateStandby(bool Active) -> bool;
			auto Wake() -> void;
		};

		struct FWorker;

		auto LaunchInternal(FTask& Task, bool bWakeWorker) -> void;
		auto NotifyGroup(FGroup& Group) -> bool;
		auto CreateNext(FGroup& Group) -> void;
		auto Take(FWorker& Worker) -> FTask*;
		auto Run(FWorker& Worker) -> void;

		static thread_local FWorker* CurrentWorker;
		std::array<FGroup, 2> Groups;
		std::array<FGlobalTaskQueue, FLocalTaskQueue::PriorityCount> GlobalQueue;
		FLocalTaskQueue GameQueue;
		uint32 GameProducerId = 0;
		std::vector<std::unique_ptr<FWorker>> Workers;
		std::atomic<uint32> Queued = 0;
		std::atomic<uint32> ActiveWorkers = 0;
	};

	inline auto TryLaunch(FTask& Task, bool bWakeWorker = true) -> bool
	{
		return FScheduler::Get().TryLaunch(Task, bWakeWorker);
	}
}
