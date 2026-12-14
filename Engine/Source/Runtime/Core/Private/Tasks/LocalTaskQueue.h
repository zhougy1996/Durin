#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"
#include "Tasks/TaskPriority.h"

namespace Durin::LowLevelTasks
{
	class FTask;

	// Only the owner pushes and pops at Bottom. Thieves take from Top.
	// Both paths compete for the last item with the same Top CAS.
	class FWorkStealingQueue final
	{
	public:
		static constexpr int64 Capacity = 1024;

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

	private:
		alignas(64) std::atomic<int64> Top = 0;
		alignas(64) std::atomic<int64> Bottom = 0;
		std::array<std::atomic<FTask*>, Capacity> Slots{};
	};

	class FLocalTaskQueue final
	{
	public:
		static constexpr size_t ForegroundLanes = static_cast<size_t>(Tasks::ETaskPriority::BackgroundHigh);
		static constexpr size_t PriorityCount = static_cast<size_t>(Tasks::ETaskPriority::BackgroundLow) + 1;

		static constexpr auto LaneCount(bool bPermitBackground) -> size_t
		{
			return bPermitBackground ? PriorityCount : ForegroundLanes;
		}

		// A full lane leaves the task with the caller for global submission at the same priority.
		auto TryEnqueue(FTask* Task, size_t Lane) -> bool { return Queues[Lane].Push(Task); }
		auto Dequeue(size_t Lane) -> FTask* { return Queues[Lane].Pop(); }
		auto StealLocal(size_t Lane) -> FTask* { return Queues[Lane].Steal(); }

		auto Steal(bool bPermitBackground) -> FTask*
		{
			for (size_t Lane = 0; Lane < LaneCount(bPermitBackground); ++Lane)
				if (auto* Task = StealLocal(Lane)) return Task;
			return nullptr;
		}

	private:
		std::array<FWorkStealingQueue, PriorityCount> Queues;
	};
}
