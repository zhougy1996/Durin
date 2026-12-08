#pragma once

#include "GlobalTaskQueue.h"
#include "BackgroundThreadPriority.h"
#include "Threading/Oversubscription.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"

namespace Durin::LowLevelTasks
{
	class FScheduler
	{
		// Single producer/owner at Bottom, multiple thieves at Top. The final
		// item is arbitrated by the same Top CAS on both paths.
		struct FLocalLane
		{
			static constexpr int64 Capacity = 1024;
			alignas(64) std::atomic<int64> Top = 0;
			alignas(64) std::atomic<int64> Bottom = 0;
			std::array<std::atomic<FTask*>, Capacity> Slots{};

			auto Push(FTask* Task) -> bool
			{
				const auto End = Bottom.load(std::memory_order_relaxed);
				if (End - Top.load(std::memory_order_acquire) >= Capacity) return false;
				Slots[End % Capacity].store(Task, std::memory_order_relaxed);
				Bottom.store(End + 1, std::memory_order_release);
				return true;
			}

			auto Pop() -> FTask*
			{
				const auto End = Bottom.load(std::memory_order_relaxed) - 1;
				Bottom.store(End);
				auto Begin = Top.load();
				FTask* Task = nullptr;
				if (Begin <= End)
				{
					Task = Slots[End % Capacity].load(std::memory_order_relaxed);
					if (Begin < End) return Task;
					if (!Top.compare_exchange_strong(Begin, Begin + 1)) Task = nullptr;
				}
				Bottom.store(End + 1, std::memory_order_relaxed);
				return Task;
			}

			auto Steal() -> FTask*
			{
				auto Begin = Top.load();
				while (Begin < Bottom.load())
				{
					auto* Task = Slots[Begin % Capacity].load(std::memory_order_relaxed);
					if (Top.compare_exchange_strong(Begin, Begin + 1)) return Task;
				}
				return nullptr;
			}
		};

		static constexpr size_t ForegroundLanes = static_cast<size_t>(Tasks::ETaskPriority::BackgroundHigh);
		static constexpr size_t PriorityCount = static_cast<size_t>(Tasks::ETaskPriority::BackgroundLow) + 1;
		using FLocalQueue = std::array<FLocalLane, PriorityCount>;

		struct FGroup
		{
			uint32 Base = 0, Capacity = 0, Created = 0;
			size_t First = 0;
			std::mutex Creation;
			std::atomic<uint32> Blocked{}, ActiveStandbys{}, Idle{};
			std::atomic<uint64> Epoch{}, StandbyEpoch{};

			// A standby blocked inside a delivery still owns its active slot. Any
			// other standby can return a surplus slot after finishing its delivery.
			auto UpdateStandby(bool Active) -> bool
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

			auto Wake() -> void
			{
				Epoch.fetch_add(1, std::memory_order_release);
				Epoch.notify_one();
			}
		};

		struct FWorker final : FRunnable
		{
			FWorker(FScheduler& InScheduler, size_t InIndex, bool bInBackground, bool bInStandby)
				: Scheduler(InScheduler), Index(InIndex), Background(bInBackground), Standby(bInStandby) {}
			auto Run() -> uint32 override
			{
				CurrentWorker = this;
				Scheduler.Run(*this);
				CurrentWorker = nullptr;
				return 0;
			}
			FScheduler& Scheduler;
			const size_t Index;
			const bool Background;
			const bool Standby;
			FLocalQueue Queue;
			std::unique_ptr<FRunnableThread> Thread;
		};

	public:
		~FScheduler() { StopWorkers(); }

		auto StartWorkers(uint32 Foreground, uint32 Background, float Ratio) -> bool
		{
			if (!std::isfinite(Ratio)) return false;
			GameProducerId = GIsGameThreadIdInitialized ? GGameThreadId : 0;
			for (size_t Index = 0; Index < Groups.size(); ++Index)
			{
				auto& Group = Groups[Index];
				Group.First = Workers.size();
				Group.Base = Index ? Background : Foreground;
				const double Limit = std::ceil(Group.Base * std::max(1.0, static_cast<double>(Ratio)));
				if (Limit >= std::numeric_limits<uint32>::max()) return false;
				Group.Capacity = static_cast<uint32>(Limit);
				for (uint32 I = 0; I < Group.Capacity; ++I)
					Workers.emplace_back(std::make_unique<FWorker>(*this, Workers.size(), Index != 0,
						I >= Group.Base));
			}
			for (auto& Group : Groups)
				while (Group.Created < Group.Base)
					if (!CreateNext(Group)) return false;
			return true;
		}

		static auto BeginBlocking() -> bool
		{
			if (!CurrentWorker || !BlockingAllowed) return false;
			auto& Scheduler = CurrentWorker->Scheduler;
			auto& Group = Scheduler.Groups[CurrentWorker->Background];
			if (Group.Capacity == Group.Base || Scheduler.Stopping.load()) return false;
			++Group.Blocked;
			Group.StandbyEpoch.fetch_add(1);
			Group.StandbyEpoch.notify_all();
			Scheduler.NotifyGroup(Group);
			return true;
		}

		static auto EndBlocking() -> void
		{
			auto& Group = CurrentWorker->Scheduler.Groups[CurrentWorker->Background];
			--Group.Blocked;
			Group.Epoch.fetch_add(1, std::memory_order_release);
			Group.Epoch.notify_all();
		}

		static auto AllowBlocking(bool Value) -> bool { return std::exchange(BlockingAllowed, Value); }

		auto StopWorkers() -> void
		{
			Stopping.store(true, std::memory_order_release);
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
		}

		auto TryLaunch(FTask& Task, bool bWakeWorker = true) -> bool
		{
			if (!Task.TryPrepareLaunch()) return false;
			const bool bWorker = CurrentWorker && &CurrentWorker->Scheduler == this;
			const bool bGame = !bWorker && GameProducerId != 0 && FPlatformLTS::GetCurrentThreadId() == GameProducerId;
			const auto Priority = static_cast<size_t>(Task.Priority);
			const bool Background = Priority >= ForegroundLanes;
			bWakeWorker |= !bWorker || CurrentWorker->Standby || (Background && !CurrentWorker->Background);
			auto* Local = bGame ? &GameQueue : !bWakeWorker ? &CurrentWorker->Queue : nullptr;
			Queued.fetch_add(1, std::memory_order_release);
			if (!Local || !(*Local)[Priority].Push(&Task)) GlobalQueue[Priority].Push(&Task);
			if (bWakeWorker)
			{
				if (Background || !NotifyGroup(Groups[0])) NotifyGroup(Groups[1]);
			}
			return true;
		}

		auto GetNumQueuedTasks() const -> uint32 { return Queued.load(std::memory_order_relaxed); }

	private:
		auto NotifyGroup(FGroup& Group) -> bool
		{
			const bool HadWaiter = Group.Idle.load() != 0;
			Group.Wake();
			if (HadWaiter || !Group.Blocked.load()) return HadWaiter;

			Private::FOversubscriptionAllowedScope NoRecursiveCreation(false);
			std::lock_guard Lock(Group.Creation);
			if (!Stopping.load() && Group.Created < Group.Capacity && Group.Created - Group.Base < Group.Blocked.load())
				return CreateNext(Group);
			return false;
		}

		auto CreateNext(FGroup& Group) -> bool
		{
			auto& Worker = Workers[Group.First + Group.Created];
			const auto Name = std::string(Worker->Background ? "BackgroundWorker-" : "ForegroundWorker-")
				+ (Worker->Standby ? "Standby-" : "") + std::to_string(Worker->Index);
			Worker->Thread.reset(FRunnableThread::Create(Worker.get(), Name.c_str(), 0,
				EThreadPriority::Normal, EThreadRole::WorkerThread));
			if (!Worker->Thread) return false;
			++Group.Created;
			return true;
		}

		auto Take(FWorker& Worker) -> FTask*
		{
			if (!Queued.load(std::memory_order_acquire)) return nullptr;
			const auto Limit = Worker.Background ? PriorityCount : ForegroundLanes;
			for (size_t Lane = 0; Lane < Limit; ++Lane)
			{
				if (auto* Task = Worker.Queue[Lane].Pop()) return Task;
				if (auto* Task = GameQueue[Lane].Steal()) return Task;
				if (auto* Task = GlobalQueue[Lane].Pop()) return Task;
			}
			for (size_t Offset = 1; Offset < Workers.size(); ++Offset)
			{
				auto& Victim = Workers[(Worker.Index + Offset) % Workers.size()]->Queue;
				for (size_t Lane = 0; Lane < Limit; ++Lane)
					if (auto* Task = Victim[Lane].Steal()) return Task;
			}
			return nullptr;
		}

		auto Run(FWorker& Worker) -> void
		{
			auto& Group = Groups[Worker.Background];
			bool ActiveStandby = false;
			for (;;)
			{
				const auto Observed = Group.Epoch.load(std::memory_order_acquire);
				if (Worker.Standby && !Stopping.load())
				{
					const auto StandbyObserved = Group.StandbyEpoch.load();
					ActiveStandby = Group.UpdateStandby(ActiveStandby);
					if (!ActiveStandby && !Stopping.load())
					{
						Group.StandbyEpoch.wait(StandbyObserved);
						continue;
					}
				}
				if (auto* Task = Take(Worker))
				{
					if (Queued.fetch_sub(1, std::memory_order_relaxed) > 1 && !NotifyGroup(Group) && !Worker.Background)
						NotifyGroup(Groups[1]);
					FBackgroundThreadPriority Priority(Task->Priority >= Tasks::ETaskPriority::BackgroundHigh);
					Task->ExecuteTask();
					continue;
				}
				if (Stopping.load(std::memory_order_acquire)) return;
				++Group.Idle;
				Group.Epoch.wait(Observed, std::memory_order_relaxed);
				--Group.Idle;
			}
		}

		inline static thread_local FWorker* CurrentWorker = nullptr;
		inline static thread_local bool BlockingAllowed = true;
		std::array<FGroup, 2> Groups;
		std::array<FGlobalTaskQueue, PriorityCount> GlobalQueue;
		FLocalQueue GameQueue;
		uint32 GameProducerId = 0;
		std::vector<std::unique_ptr<FWorker>> Workers;
		std::atomic<uint32> Queued = 0;
		std::atomic<bool> Stopping = false;
	};
}
