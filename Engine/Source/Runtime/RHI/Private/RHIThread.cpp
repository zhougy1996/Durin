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
		Tasks::FTask DispatchTail;
		uint64 LastSubmittedSerial = 0;
		uint64 CompletedSerial = 0;
		uint64 OutstandingEntryCount = 0;
		uint64 OutstandingBatchCount = 0;
		uint64 OutstandingPayloadBytes = 0;
		uint64 ActivePayloadGrowth = 0;
		uint64 PeakOutstandingEntryCount = 0;
		uint64 PeakOutstandingBatchCount = 0;
		uint64 PeakOutstandingPayloadBytes = 0;
		bool bConsumerReady = false;
		mutable std::mutex Mutex;
		mutable std::condition_variable CompletionCV;

		// Ordered work cannot pass a suspended translation. Unrelated named
		// tasks can still run while its prerequisite is outstanding.
		auto Dispatch(const Tasks::FTask& Gate, TMoveOnlyFunction<void()> Command) -> Tasks::FTask
		{
			if (Gate.IsCompleted())
			{
				Queue->EnqueueCommand(std::move(Command));
				return {};
			}
			return Tasks::Launch("RHI.DispatchPublishedLists",
				[Queue = Queue, Command = std::move(Command)]() mutable {
					Queue->EnqueueCommand(std::move(Command));
				}, Tasks::Prerequisites(Gate), Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		}

		struct FTranslation
		{
			FState& Owner;
			std::function<Tasks::FTask()> Advance;
			TMoveOnlyFunction<void()> Submit;
			Tasks::FTaskEvent Ready;

			auto operator()() -> void
			{
				auto Gate = Advance();
				if (Gate.IsValid())
				{
					// Resume as an ordered command. A named task would still be
					// unpublished when the last submission closes queue admission.
					Owner.Dispatch(Gate, std::move(*this));
					return;
				}
				// This entry owns the FIFO until it returns. Release its captures
				// and allow subsequent entries to queue behind the final submit.
				Advance = {};
				Ready.Trigger();
				Submit();
			}
		};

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

	auto FRHIThread::Enqueue(FRHIThreadWork&& Work) -> uint64
	{
		if (IsInRHIThread())
		{
			RHITerminateOnFailure("RHI queue", "SelfEnqueue");
		}
		if (!Work.Execute)
		{
			RHITerminateOnFailure("RHI queue", "InvalidWork");
		}

		std::lock_guard Lock(State->Mutex);
		if (State->AdmissionState != ERHIThreadAdmissionState::Running)
		{
			RHITerminateOnFailure("RHI queue", "RHI thread is closed");
		}
		if (State->LastSubmittedSerial == std::numeric_limits<uint64>::max())
		{
			RHITerminateOnFailure("RHI queue", "SerialExhausted");
		}

		DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Enqueue.Admit");
		require(Work.PayloadBytes <= std::numeric_limits<uint64>::max() - State->OutstandingPayloadBytes);
		require(Work.BatchCount <= std::numeric_limits<uint64>::max() - State->OutstandingBatchCount);
		const uint64 Serial = ++State->LastSubmittedSerial;
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("serial={} outstandingEntries={} batches={} payloadBytes={}", Serial, State->OutstandingEntryCount, Work.BatchCount, Work.PayloadBytes));
		++State->OutstandingEntryCount;
		State->OutstandingBatchCount += Work.BatchCount;
		State->OutstandingPayloadBytes += Work.PayloadBytes;
		State->PeakOutstandingEntryCount = std::max(
			State->PeakOutstandingEntryCount, State->OutstandingEntryCount);
		State->PeakOutstandingBatchCount = std::max(
			State->PeakOutstandingBatchCount, State->OutstandingBatchCount);
		State->PeakOutstandingPayloadBytes = std::max(
			State->PeakOutstandingPayloadBytes, State->OutstandingPayloadBytes);
		auto Translate = std::move(Work.Translate);
		auto Command = [Owner = State.get(), Serial, Entry = std::move(Work)]() mutable {
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Consumer.Execute");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("serial={} batches={} payloadBytes={}", Serial, Entry.BatchCount, Entry.PayloadBytes));
				Entry.Execute();
			}
			const auto BatchCount = Entry.BatchCount;
			const auto PayloadBytes = Entry.PayloadBytes;
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RHI.Consumer.ReleaseWork");
				Entry = {};
			}
			{
				std::lock_guard CompletionLock(Owner->Mutex);
				check(Owner->CompletedSerial + 1 == Serial);
				--Owner->OutstandingEntryCount;
				Owner->OutstandingBatchCount -= BatchCount;
				Owner->OutstandingPayloadBytes -= PayloadBytes + std::exchange(Owner->ActivePayloadGrowth, 0);
				Owner->CompletedSerial = Serial;
				if (!Owner->OutstandingEntryCount && Owner->AdmissionState == ERHIThreadAdmissionState::Draining)
					Owner->Queue->CloseAdmission();
			}
			Owner->CompletionCV.notify_all();
		};
		if (Translate)
		{
			Tasks::FTaskEvent Ready("RHI.TranslationComplete");
			State->Dispatch(State->DispatchTail, FState::FTranslation{*State, std::move(Translate), std::move(Command), Ready});
			State->DispatchTail = Ready;
		}
		else State->DispatchTail = State->Dispatch(State->DispatchTail, std::move(Command));
		// std::function's moved-from state is valid but otherwise unspecified.
		// Make accepted submission ownership explicit on every standard library.
		Work = {};
		return Serial;
	}

	auto FRHIThread::EnqueueSynchronous(FRHIThreadWork&& Work) -> void
	{
		WaitForSerial(Enqueue(std::move(Work)));
	}

	auto FRHIThread::AccountPublishedPayload(uint64 Bytes) -> void
	{
		CheckRHIThread();
		std::lock_guard Lock(State->Mutex);
		require(Bytes <= std::numeric_limits<uint64>::max() - State->OutstandingPayloadBytes);
		State->OutstandingPayloadBytes += Bytes;
		State->ActivePayloadGrowth += Bytes;
		State->PeakOutstandingPayloadBytes = std::max(State->PeakOutstandingPayloadBytes, State->OutstandingPayloadBytes);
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
			.OutstandingBatchCount = State->OutstandingBatchCount,
			.OutstandingPayloadBytes = State->OutstandingPayloadBytes,
			.PeakOutstandingEntryCount = State->PeakOutstandingEntryCount,
			.PeakOutstandingBatchCount = State->PeakOutstandingBatchCount,
			.PeakOutstandingPayloadBytes = State->PeakOutstandingPayloadBytes,
		};
	}
} // namespace Durin
