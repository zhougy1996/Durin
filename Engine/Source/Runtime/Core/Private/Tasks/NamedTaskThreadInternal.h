#pragma once

#include "TaskRuntime.h"
#include "Tasks/Private/NamedTaskThread.h"
#include "Tasks/TaskPriority.h"
#include "Threading/Private/EventCount.h"

namespace Durin
{
	constexpr auto IsGameAffinityTarget(Tasks::ETaskThread Target) -> bool
	{
		return Target == Tasks::ETaskThread::GameThread || Target == Tasks::ETaskThread::GameThread_Local;
	}

	constexpr auto IsRenderAffinityTarget(Tasks::ETaskThread Target) -> bool
	{
		return Target == Tasks::ETaskThread::RenderThread || Target == Tasks::ETaskThread::RenderThread_Local;
	}

	constexpr auto IsRHIAffinityTarget(Tasks::ETaskThread Target) -> bool
	{
		using enum Tasks::ETaskThread;
		return Target == RHIThread || Target == RHIThread_Local;
	}

	constexpr auto IsOwnedQueueTarget(Tasks::ETaskThread Target) -> bool
	{
		return IsGameAffinityTarget(Target) || IsRenderAffinityTarget(Target) || IsRHIAffinityTarget(Target);
	}

	auto ResolveOwnerQueue(Tasks::ETaskThread& Target, const char* Name) -> std::shared_ptr<Private::FNamedTaskThread>;
	auto GetGameQueue() -> std::shared_ptr<Private::FNamedTaskThread>;
	auto IsProcessingGameThreadTasks() -> bool;
	auto GetCurrentNamedThread() -> Private::FNamedTaskThread*;

	struct FNamedThreadWaitTarget
	{
		// Targeted claims may reenter the queue. A queue already on the processing stack cannot dispatch unrelated work.
		static auto Current(Tasks::ETaskThread Target) -> FNamedThreadWaitTarget
		{
			auto* CurrentOwner = GetCurrentNamedThread();
			if (CurrentOwner && CurrentOwner->Owns(Target) && !CurrentOwner->IsProcessing(Target))
				return {.Owner = CurrentOwner, .QueueThread = Target};
			return {};
		}

		auto ProcessOne() const -> bool
		{
			return Owner && Owner->ProcessOne(QueueThread);
		}

		auto ExchangeWaiter(Private::FEventCount* Next) const -> Private::FEventCount*
		{
			return Owner ? Owner->ExchangeWaiter(QueueThread, Next) : nullptr;
		}

		Private::FNamedTaskThread* Owner = nullptr;
		Tasks::ETaskThread QueueThread = Tasks::ETaskThread::GameThread;
	};

	// Waiters on different queues subscribe to arrivals independently.
	struct FNamedThreadWait
	{
		FNamedThreadWait(FNamedThreadWaitTarget InQueue, Private::FEventCount& InSignal)
			: Queue(std::move(InQueue)), Signal(InSignal)
		{
			PreviousWaiter = Queue.ExchangeWaiter(&Signal);
		}

		FNamedThreadWait(const FNamedThreadWait&) = delete;
		auto operator=(const FNamedThreadWait&) -> FNamedThreadWait& = delete;
		~FNamedThreadWait()
		{
			Queue.ExchangeWaiter(PreviousWaiter);
		}

		auto WaitForProgress(uint64 Observed, const FTaskWaitDeadline& Deadline) -> void
		{
			if (Deadline.IsExpired() || Queue.ProcessOne()) return;
			Signal.WaitFor(Observed, Deadline.Remaining());
		}

		FNamedThreadWaitTarget Queue;
		Private::FEventCount& Signal;
		Private::FEventCount* PreviousWaiter = nullptr;
	};
} // namespace Durin
