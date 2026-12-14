#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "LowLevelScheduler.h"
#include "Misc/AssertionMacros.h"
#include "NamedTaskThreadInternal.h"
#include "Profiling/Profiling.h"
#include "TaskRuntime.h"
#include "TaskSchedulerInternal.h"
#include "Tasks/Private/LowLevelTask.h"
#include "Tasks/Private/TaskRefCount.h"
#include "Templates/RefCounting.h"
#include "Threading/Private/EventCount.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	static auto RunParallelFor(const char* Name, uint64 Num, uint64 MinBatchSize, FParallelForFunction& Body,
		Tasks::EParallelForFlags Flags) noexcept -> void
	{
		if (Num == 0) return;
		requiref(MinBatchSize > 0, "ParallelFor requires a positive minimum batch size.");
		using enum Tasks::EParallelForFlags;
		requiref(!EnumHasAnyFlags(Flags, ~(ForceSingleThread | PumpRenderingThread | BackgroundPriority)), "Unknown ParallelFor flags.");
		requiref(Body, "ParallelFor function is empty.");
		const char* DebugName = Name ? Name : "ParallelFor";
		auto Visit = [&](uint64 Begin, uint64 End) {
			for (uint64 Index = Begin; Index < End; ++Index) Body(Index);
		};

		uint64 Participants = 1;
		if (Num > 1 && !EnumHasAnyFlags(Flags, ForceSingleThread))
		{
			const uint64 Workers = GetTaskSchedulerWorkerCount();
			// Round Num / MinBatchSize to the nearest integer without overflowing.
			const uint64 Desired = Num / MinBatchSize + (Num % MinBatchSize > (MinBatchSize - 1) / 2);
			Participants = std::min(Workers, Desired) + !IsInWorkerThread();
		}
		if (Participants <= 1)
		{
			InvokeTaskBody(DebugName, [&] { Visit(0, Num); });
			return;
		}

		// UE balances ordinary loops over several batches per participant.
		const uint64 BatchSize = 1 + (Num - 1) / (Participants * 6);
		const uint64 BatchCount = 1 + (Num - 1) / BatchSize;
		Participants = std::min(Participants, BatchCount);
		std::atomic<uint64> NextBatch{0};
		auto RunBatches = [&] {
			for (;;)
			{
				const uint64 Batch = NextBatch.fetch_add(1, std::memory_order_relaxed);
				if (Batch >= BatchCount) return;
				const uint64 Begin = Batch * BatchSize;
				Visit(Begin, Begin + std::min(BatchSize, Num - Begin));
			}
		};

		const auto Role = GetCurrentThreadRole();
		const bool LatencySensitive = Role == EThreadRole::GameThread || Role == EThreadRole::RenderingThread || Role == EThreadRole::RHIThread;
		const auto Priority = EnumHasAnyFlags(Flags, BackgroundPriority) ? Tasks::ETaskPriority::BackgroundNormal
			: LatencySensitive ? Tasks::ETaskPriority::High : Tasks::ETaskPriority::Inherit;
		FTaskScheduler::GetForAdmission("ParallelFor");
		LowLevelTasks::FScheduler::Get().CheckWorkerPriority(LowLevelTasks::FTask::ResolvePriority(Priority));
		auto RunWorker = [&] {
			DURIN_PROFILE_CPU_ZONE_NAMED("ParallelFor.Worker");
			InvokeTaskBody(DebugName, RunBatches);
		};

		// The join covers access to the caller's stack. Expedited queue entries
		// can outlive it, so their storage and completion signal share a lifetime.
		struct FWorkerGroup final : Private::FTaskRefCount
		{
			FWorkerGroup(uint32 Count, decltype(RunWorker)& InRun)
				: Run(InRun), Remaining(Count), Deliveries(Count) {}

			auto Execute() -> void
			{
				Run();
				if (Remaining.fetch_sub(1, std::memory_order_acq_rel) == 1)
					Finished.Notify();
			}

			decltype(RunWorker)& Run;
			std::atomic<uint32> Remaining;
			Private::FEventCount Finished;
			std::vector<LowLevelTasks::FTask> Deliveries;
		};
		auto Group = MakeRefCount<FWorkerGroup>(static_cast<uint32>(Participants - 1), RunWorker);
		for (auto& Delivery : Group->Deliveries)
		{
			Delivery.Init<&FWorkerGroup::Execute>(*Group.GetReference(), Priority);
			Group->AddRef();
			const bool Launched = LowLevelTasks::TryLaunch(Delivery);
			require(Launched);
		}
		InvokeTaskBody(DebugName, RunBatches);

		// Claim queued participants before parking, including in saturated nested loops.
		for (auto& Delivery : Group->Deliveries)
			Delivery.TryExpedite();

		if (!Group->Remaining.load(std::memory_order_acquire)) return;
		const auto Queue = EnumHasAnyFlags(Flags, PumpRenderingThread)
			? FNamedThreadWaitTarget::Current(Tasks::ETaskThread::RenderThread_Local) : FNamedThreadWaitTarget{};
		FNamedThreadWait Wait(Queue, Group->Finished);
		const FTaskWaitDeadline Never(std::numeric_limits<double>::infinity());
		for (;;)
		{
			const auto Token = Group->Finished.PrepareWait();
			if (!Group->Remaining.load(std::memory_order_acquire)) return;
			Wait.WaitForProgress(Token, Never);
		}
	}

	auto Tasks::ParallelFor(const char* Name, uint64 Num, FParallelForFunction Body,
		EParallelForFlags Flags) -> void
	{
		RunParallelFor(Name, Num, 1, Body, Flags);
	}

	auto Tasks::ParallelFor(const char* Name, uint64 Num, uint64 MinBatchSize, FParallelForFunction Body,
		EParallelForFlags Flags) -> void
	{
		RunParallelFor(Name, Num, MinBatchSize, Body, Flags);
	}

} // namespace Durin
