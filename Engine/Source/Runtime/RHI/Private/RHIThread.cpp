#include "Backend/RHICreation.h"
#include "RHIThread.h"

#include "CoreGlobals.h"
#include "Profiling/Profiling.h"
#include "Tasks/Private/NamedTaskThread.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto IsInRHIExecutionThread() -> bool
	{
		if (GRHIThread) return GetCurrentThread() == GRHIThread;
		return IsInRenderingThread()
			|| (!GRenderingThread && GIsGameThreadIdInitialized && IsInGameThread());
	}

	auto CheckRHIExecutionThread() -> void
	{
		checkf(IsInRHIExecutionThread(),
			"Expected RHI execution thread (dedicated owner, rendering thread, or game thread without a rendering thread), current thread is {}.",
			GetCurrentThreadName());
	}

	class FRHIThread::FState
	{
	public:
		bool bStoppedPermanently = false;
		ERHIThreadAdmissionState AdmissionState = ERHIThreadAdmissionState::Stopped;
		std::shared_ptr<Private::FNamedTaskThread> Queue;
		// Native retirement stays FIFO. A backend may release the encoder
		// for another replay before its retirement command is publishable.
		Tasks::FTask PublicationTail;
		Tasks::FTask LastClose;
		uint64 LastSubmittedSerial = 0;
		uint64 CompletedSerial = 0;
		uint64 OutstandingEntryCount = 0;
		bool bConsumerReady = false;
		mutable std::mutex Mutex;
		mutable std::condition_variable CompletionCV;

		// Final submission is a queue command. It runs after the named task
		// has completed, so the last serial can safely close task admission.
		auto AdmitLocked(const FRHIThreadWork& Work) -> uint64;


		auto BeginDrain() -> void
		{
			std::lock_guard Lock(Mutex);
			if (AdmissionState == ERHIThreadAdmissionState::Running)
			{
				AdmissionState = ERHIThreadAdmissionState::Draining;
				// Accepted submissions may still need to resume on this queue.
				if (!OutstandingEntryCount) Queue->CloseAdmission();
				Queue->Notify();
			}
		}
	};

	class FRHIThread::FRunnableOwner final : public FRunnable
	{
	public:
		explicit FRunnableOwner(FState& InState)
			: State(InState)
		{
		}

		auto Run() -> uint32 override
		{
			{
				std::unique_lock Lock(State.Mutex);
				State.CompletionCV.wait(Lock, [this] { return bool(State.Queue); });
				State.Queue->AttachToCurrentThread();
				State.bConsumerReady = true;
				State.CompletionCV.notify_all();
			}
			for (;;)
			{
				const auto Observed = State.Queue->PrepareWait();
				const auto Count = State.Queue->MainWorkCount();
				for (size_t Index = 0; Index < Count; ++Index)
					if (!State.Queue->ProcessMainLoopEntry()) break;
				if (State.Queue->ProcessOne(Tasks::ETaskThread::RHIThread_Local) || Count) continue;
				{
					std::lock_guard Lock(State.Mutex);
					if (State.AdmissionState == ERHIThreadAdmissionState::Draining &&
						!State.OutstandingEntryCount && State.Queue->PrepareWait() == Observed && !State.Queue->MainWorkCount()) break;
				}
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Consumer.IdleWait");
				State.Queue->Wait(Observed);
			}
			State.Queue->DetachFromCurrentThread();

			{
				std::lock_guard Lock(State.Mutex);
				State.AdmissionState = ERHIThreadAdmissionState::Stopped;
				State.bConsumerReady = false;
				State.CompletionCV.notify_all();
			}
			return 0;
		}

		auto Stop() -> void override
		{
			State.BeginDrain();
		}

	private:
		FState& State;
	};

	FRHIThread::FRHIThread()
		: State(std::make_unique<FState>())
	{
	}

	FRHIThread::~FRHIThread()
	{
		Stop();
	}

	auto FRHIThread::Start() -> bool
	{
		std::unique_lock Lock(State->Mutex);
		if (!IsTaskSchedulerRunning() || State->AdmissionState != ERHIThreadAdmissionState::Stopped
			|| State->bStoppedPermanently || Thread || GRHIThread)
		{
			return false;
		}

		RunnableOwner = std::make_unique<FRunnableOwner>(*State);
		Thread.reset(FRunnableThread::Create(
			RunnableOwner.get(), "RHIThread", 0,
			EThreadPriority::Normal, EThreadRole::RHIThread));
		if (!Thread)
		{
			RunnableOwner.reset();
			return false;
		}
		State->AdmissionState = ERHIThreadAdmissionState::Running;
		GRHIThread = Thread.get();
		State->Queue = Private::FNamedTaskThread::Open(Tasks::ETaskThread::RHIThread);
		State->CompletionCV.notify_all();
		State->CompletionCV.wait(Lock, [this]() {
			return State->bConsumerReady
				|| State->AdmissionState == ERHIThreadAdmissionState::Stopped;
		});
		return State->bConsumerReady;
	}

	auto FRHIThread::BeginDrain() -> void
	{
		State->BeginDrain();
	}

	auto FRHIThread::Stop() -> void
	{
		{
			std::lock_guard Lock(State->Mutex);
			State->bStoppedPermanently = true;
		}
		BeginDrain();
		if (Thread)
		{
			Thread->WaitForCompletion();
			if (GRHIThread == Thread.get())
			{
				GRHIThread = nullptr;
			}
			State->Queue->Unpublish();
			Thread.reset();
		}
		RunnableOwner.reset();
	}

	auto FRHIThread::FState::AdmitLocked(const FRHIThreadWork& Work) -> uint64
	{
		if (IsInRHIThread())
		{
			RHITerminateOnFailure("RHI queue", "SelfEnqueue");
		}
		if (!Work.Execute)
		{
			RHITerminateOnFailure("RHI queue", "InvalidWork");
		}

		if (AdmissionState != ERHIThreadAdmissionState::Running)
		{
			RHITerminateOnFailure("RHI queue", "RHI thread is closed");
		}
		if (LastSubmittedSerial == std::numeric_limits<uint64>::max())
		{
			RHITerminateOnFailure("RHI queue", "SerialExhausted");
		}

		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Enqueue.Admit");
		const uint64 Serial = ++LastSubmittedSerial;
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("serial={} outstandingEntries={}", Serial, OutstandingEntryCount));
		++OutstandingEntryCount;
		return Serial;
	}

	auto FRHIThread::CaptureLastClose() const -> Tasks::FTask
	{
		std::lock_guard Lock(State->Mutex);
		return State->LastClose;
	}

	auto FRHIThread::Enqueue(FRHIThreadWork&& Work) -> uint64
	{
		return EnqueueAfter(std::move(Work), {}, Tasks::FTaskEvent("RHI.QueueClosed"));
	}

	auto FRHIThread::EnqueueAfter(FRHIThreadWork&& Work, const Tasks::FTask& Ready, Tasks::FTaskEvent Closed) -> uint64
	{
		std::lock_guard Lock(State->Mutex);
		const auto Serial = State->AdmitLocked(Work);
		State->LastClose = Closed;
		// Moving std::function can leave a copy of a small callable in the producer.
		auto Command = [Owner = State.get(), Serial, Closed = std::move(Closed), Entry = std::exchange(Work, {})]() mutable {
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Consumer.Execute");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("serial={}", Serial));
				Entry.Execute();
			}
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Consumer.ReleaseWork");
				Entry = {};
			}
			{
				std::lock_guard CompletionLock(Owner->Mutex);
				check(Owner->CompletedSerial + 1 == Serial);
				--Owner->OutstandingEntryCount;
				Owner->CompletedSerial = Serial;
				if (!Owner->OutstandingEntryCount && Owner->AdmissionState == ERHIThreadAdmissionState::Draining)
					Owner->Queue->CloseAdmission();
			}
			Closed.Trigger();
			Owner->CompletionCV.notify_all();
		};
		if (Ready.IsCompleted() && State->PublicationTail.IsCompleted())
		{
			State->Queue->EnqueueCommand(std::move(Command));
			State->PublicationTail = {};
		}
		else
		{
			State->PublicationTail = Tasks::Launch("RHI.QueueSubmit",
				[Queue = State->Queue, Command = std::move(Command)]() mutable {
					Queue->EnqueueCommand(std::move(Command));
				}, Tasks::Prerequisites(State->PublicationTail, Ready), Tasks::ETaskPriority::Default,
				Tasks::EExtendedTaskPriority::Inline);
		}
		return Serial;
	}

	auto FRHIThread::EnqueueSynchronous(FRHIThreadWork&& Work) -> void
	{
		WaitForSerial(Enqueue(std::move(Work)));
	}

	auto FRHIThread::WaitForSerial(uint64 Serial) const -> void
	{
		if (IsInRHIThread())
		{
			RHITerminateOnFailure("RHI queue", "SelfWait");
		}
		if (Serial == 0) return;
		std::unique_lock Lock(State->Mutex);
		if (Serial > State->LastSubmittedSerial)
			RHITerminateOnFailure("RHI queue", "Wait for unsubmitted serial");
		State->CompletionCV.wait(Lock, [this, Serial]() {
			return State->CompletedSerial >= Serial;
		});
	}

	auto FRHIThread::Flush() const -> void
	{
		WaitForSerial(CaptureLastSubmittedSerial());
	}

	auto FRHIThread::CaptureLastSubmittedSerial() const -> uint64
	{
		std::lock_guard Lock(State->Mutex);
		return State->LastSubmittedSerial;
	}

	auto FRHIThread::GetStats() const -> FRHIThreadStats
	{
		std::lock_guard Lock(State->Mutex);
		return {
			.AdmissionState = State->AdmissionState,
			.LastSubmittedSerial = State->LastSubmittedSerial,
			.CompletedSerial = State->CompletedSerial,
			.OutstandingEntryCount = State->OutstandingEntryCount,
		};
	}
} // namespace Durin
