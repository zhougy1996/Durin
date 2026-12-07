#pragma once

#include "GlobalTaskQueue.h"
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

		using FLocalQueue = std::array<FLocalLane, 3>;

		struct FWorker final : FRunnable
		{
			FWorker(FScheduler& InScheduler, size_t InIndex) : Scheduler(InScheduler), Index(InIndex) {}
			auto Run() -> uint32 override
			{
				CurrentWorker = this;
				Scheduler.Run(*this);
				CurrentWorker = nullptr;
				return 0;
			}
			FScheduler& Scheduler;
			const size_t Index;
			FLocalQueue Queue;
			std::unique_ptr<FRunnableThread> Thread;
		};

	public:
		~FScheduler() { StopWorkers(); }

		auto StartWorkers(uint32 Count) -> bool
		{
			GameProducerId = GIsGameThreadIdInitialized ? GGameThreadId : 0;
			for (uint32 Index = 0; Index < Count; ++Index)
				Workers.emplace_back(std::make_unique<FWorker>(*this, Index));
			for (auto& Worker : Workers)
			{
				const auto Name = "EngineWorker-" + std::to_string(Worker->Index);
				Worker->Thread.reset(FRunnableThread::Create(Worker.get(), Name.c_str(), 0,
					EThreadPriority::Normal, EThreadRole::WorkerThread));
				if (!Worker->Thread) return false;
			}
			return true;
		}

		auto StopWorkers() -> void
		{
			Stopping.store(true, std::memory_order_release);
			Epoch.fetch_add(1, std::memory_order_release);
			Epoch.notify_all();
			for (auto& Worker : Workers)
				if (Worker->Thread) Worker->Thread->WaitForCompletion();
			Workers.clear();
		}

		auto TryLaunch(FTask& Task, bool bWakeWorker = true) -> bool
		{
			if (!Task.TryPrepareLaunch()) return false;
			const bool bWorker = CurrentWorker && &CurrentWorker->Scheduler == this;
			const bool bGame = !bWorker && GameProducerId != 0 && FPlatformLTS::GetCurrentThreadId() == GameProducerId;
			auto* Local = bGame ? &GameQueue : bWorker && !bWakeWorker ? &CurrentWorker->Queue : nullptr;
			const auto Priority = static_cast<size_t>(Task.Priority);
			Queued.fetch_add(1, std::memory_order_release);
			if (!Local || !(*Local)[Priority].Push(&Task)) GlobalQueue[Priority].Push(&Task);
			if (bWakeWorker || !bWorker)
			{
				Epoch.fetch_add(1, std::memory_order_release);
				Epoch.notify_one();
			}
			return true;
		}

		auto GetNumQueuedTasks() const -> uint32 { return Queued.load(std::memory_order_relaxed); }

	private:
		auto Take(FWorker& Worker) -> FTask*
		{
			if (!Queued.load(std::memory_order_acquire)) return nullptr;
			for (size_t Lane = 0; Lane < GlobalQueue.size(); ++Lane)
			{
				if (auto* Task = Worker.Queue[Lane].Pop()) return Task;
				if (auto* Task = GameQueue[Lane].Steal()) return Task;
				if (auto* Task = GlobalQueue[Lane].Pop()) return Task;
			}
			for (size_t Offset = 1; Offset < Workers.size(); ++Offset)
			{
				auto& Victim = Workers[(Worker.Index + Offset) % Workers.size()]->Queue;
				for (auto& Lane : Victim)
					if (auto* Task = Lane.Steal()) return Task;
			}
			return nullptr;
		}

		auto Run(FWorker& Worker) -> void
		{
			for (;;)
			{
				const auto Observed = Epoch.load(std::memory_order_acquire);
				if (auto* Task = Take(Worker))
				{
					Queued.fetch_sub(1, std::memory_order_relaxed);
					Task->ExecuteTask();
					continue;
				}
				if (Stopping.load(std::memory_order_acquire)) return;
				Epoch.wait(Observed, std::memory_order_relaxed);
			}
		}

		inline static thread_local FWorker* CurrentWorker = nullptr;
		std::array<FGlobalTaskQueue, 3> GlobalQueue;
		FLocalQueue GameQueue;
		uint32 GameProducerId = 0;
		std::vector<std::unique_ptr<FWorker>> Workers;
		std::atomic<uint32> Queued = 0;
		std::atomic<uint64> Epoch = 0;
		std::atomic<bool> Stopping = false;
	};
}
