#include "VulkanSubmission.h"
#include "Backend/RHICompletionBackend.h"
#include "RenderTracing.h"

#include "VulkanCommandBuffer.h"
#include "VulkanDevice.h"
#include "VulkanDescriptorSets.h"
#include "VulkanContext.h"
#include "VulkanQueue.h"
#include "VulkanGPUTiming.h"
#include "VulkanRHIPrivate.h"
#include "Profiling/Profiling.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"
#include <exception>

namespace Durin::VulkanRHI
{
	namespace
	{
		thread_local const FVulkanDevice* SubmissionDevice = nullptr;
	}

	bool FVulkanSubmissionCoordinator::HasPendingSubmissions() const
	{
		return std::ranges::any_of(Device.GetPhysicalQueues(), [](const auto* Queue) {
			return !Queue->PendingSubmission.empty();
		});
	}

	void FVulkanSubmissionCoordinator::AbandonSubmissions()
	{
		for (auto* Queue : Device.GetPhysicalQueues())
		{
			Queue->ReportDepth(0, true);
			Queue->NextWait = 0;
		}
	}

	void FVulkanSubmissionCoordinator::DiscardQueued()
	{
		CheckRHIExecutionThread();
		for (auto* Queue : Device.GetPhysicalQueues())
		{
			Queue->PendingSubmission.clear();
			Queue->LastEnqueued = Queue->GetLastAssignedSyncPoint();
		}
	}

	// The RHI owner is the only writer to the inbox. Native preparation,
	// driver calls and cancellation all run outside its lock.
	class FVulkanSubmissionCoordinator::FSubmissionThread final : public FRunnable
	{
	private:
		using FClock = IVulkanSubmissionObserver::FClock;
		struct FRequest
		{
			FBatch Payloads;
			FClock::time_point Enqueued;
		};
	public:
		explicit FSubmissionThread(FVulkanSubmissionCoordinator& InOwner) : Owner(InOwner) {}

		bool Start()
		{
			Worker.reset(FRunnableThread::Create(this, "RHISubmissionThread"));
			return Worker != nullptr;
		}

		~FSubmissionThread() override
		{
			if (!Worker) return;
			{
				std::lock_guard Lock(Mutex);
				require(Pending.empty() && !Failure);
				Stopping = true;
			}
			Work.notify_one();
			Worker->WaitForCompletion();
		}

		void Enqueue(FBatch&& Batch)
		{
			std::unique_lock Lock(Mutex);
			if (Failure) Rethrow(Lock);
			const bool Wake = Pending.empty();
			const auto Enqueued = Owner.Device.GetSubmissionObserver() ? FClock::now() : FClock::time_point{};
			Pending.push_back({std::move(Batch), Enqueued});
			Lock.unlock();
			if (Wake) Work.notify_one();
		}

		void NotifySubmission()
		{
			// A single request can submit several queues. Wake the RHI owner
			// before entering another driver call, even within that request.
			std::lock_guard Lock(Mutex);
			Progress.notify_one();
		}

		void Wait(auto Reached)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.WaitForAcceptance");
			std::unique_lock Lock(Mutex);
			if (Failure) Rethrow(Lock);
			// Only the RHI owner appends requests. The worker keeps the
			// active request at the front until driver acceptance.
			auto* Observer = Owner.Device.GetSubmissionObserver();
			if (Reached()) return;
			const bool Waiting = !Pending.empty();
			const auto Begin = Waiting && Observer ? FClock::now() : FClock::time_point{};
			Progress.wait(Lock, [&] { return Pending.empty() || Failure || Reached(); });
			if (Failure) Rethrow(Lock);
			const bool CheckGaps = !Reached();
			Lock.unlock();
			if (Waiting && Observer) Observer->OnWait(IVulkanSubmissionObserver::EWait::Acceptance, Begin, FClock::now());
			if (CheckGaps && Owner.HasPendingSubmissions())
			{
				Owner.AbandonSubmissions();
				Owner.DiscardQueued();
				throw std::runtime_error("Vulkan submission closed with a missing producer or dependency cycle.");
			}
		}

	private:
		[[noreturn]] void Rethrow(std::unique_lock<std::mutex>& Lock)
		{
			// The worker has stopped consuming. Cancel all unaccepted owners
			// on the RHI thread after releasing the queue lock.
			std::deque<FRequest> Rejected;
			Rejected.swap(Pending);
			auto Error = std::exchange(Failure, {});
			Lock.unlock();
			Owner.DiscardQueued();
			std::rethrow_exception(Error);
		}

		uint32 Run() override
		{
			SubmissionDevice = &Owner.Device;
			std::unique_lock Lock(Mutex);
			for (;;)
			{
				Work.wait(Lock, [&] { return Stopping || (!Failure && !Pending.empty()); });
				if (Stopping) break;

				// Appending preserves the front reference. Only this worker
				// touches the active payloads until it hands back a failure.
				auto& Request = Pending.front();
				const auto Depth = Pending.size();
				Lock.unlock();
				try
				{
					if (auto* Observer = Owner.Device.GetSubmissionObserver())
						Observer->OnRequestStart(Depth, Request.Enqueued, FClock::now());
					Owner.SubmitQueued(Request.Payloads);
				}
				catch (...)
				{
					Owner.AbandonSubmissions();
					Lock.lock();
					Failure = std::current_exception();
					Progress.notify_one();
					continue;
				}
				Lock.lock();
				Pending.pop_front();
				if (Pending.empty()) Progress.notify_one();
			}
			SubmissionDevice = nullptr;
			return 0;
		}

		FVulkanSubmissionCoordinator& Owner;
		std::unique_ptr<FRunnableThread> Worker;
		std::mutex Mutex;
		std::condition_variable Work, Progress;
		std::deque<FRequest> Pending;
		std::exception_ptr Failure;
		bool Stopping = false;
	};

	void FVulkanSubmissionCoordinator::SubmitQueued(FBatch& Batch)
	{
		auto* Observer = Device.GetSubmissionObserver();
		using FClock = IVulkanSubmissionObserver::FClock;
		auto Begin = Observer ? FClock::now() : FClock::time_point{};
		for (auto& Payload : Batch)
		{
			require(Payload && Device.FindQueue(Payload->Queue.GetId()) == &Payload->Queue);
			Payload->Queue.PendingSubmission.push_back(std::move(Payload));
		}
		// Reuse the request for each ready group. On failure it returns
		// to the RHI owner along with the remaining queue contents.
		Batch.clear();
		bool Progress;
		do
		{
			Progress = false;
			for (auto* Queue : Device.GetPhysicalQueues())
			{
				if (Queue->PendingSubmission.empty()) continue;
				Queue->CollectReady(Batch);
				if (Batch.empty()) continue;
				if (Observer) Observer->OnSchedule(Batch.size(), Begin, FClock::now());
				if (Queue->SubmitPayloads(Batch)) Device.KickInterruptThread();
				if (Thread) Thread->NotifySubmission();
				Batch.clear();
				Progress = true;
				if (Observer) Begin = FClock::now();
			}
		} while (Progress && HasPendingSubmissions());

		for (auto* Queue : Device.GetPhysicalQueues())
			Queue->ReportDepth(Queue->PendingSubmission.size());
	}

	FVulkanSubmissionCoordinator::FVulkanSubmissionCoordinator(FVulkanDevice& InDevice) : Device(InDevice) {}
	FVulkanSubmissionCoordinator::~FVulkanSubmissionCoordinator() = default;

	bool FVulkanSubmissionCoordinator::IsSubmissionThread(const FVulkanDevice& Device)
	{
		return SubmissionDevice == &Device;
	}

	void FVulkanSubmissionCoordinator::EnqueueEndOfPipeTask(TMoveOnlyFunction<void(bool)> Task)
	{
		CheckRHIExecutionThread();
		// The executor has handed off every earlier prefix. No recording table is needed.
		check(PendingPayloads.empty());
		std::span<FVulkanQueue* const> Queues = Device.GetPhysicalQueues();
		if (std::ranges::any_of(Queues, &FVulkanQueue::HasFailed)) Queues = {};
		FBatch Markers;
		Markers.reserve(Queues.size());
		std::vector<FRHIGPUSyncPointRef> Signals;
		Signals.reserve(Queues.size());
		std::vector<Tasks::FTask> Prerequisites;
		Prerequisites.reserve(Queues.size() + 1);
		if (EndOfPipeTask.IsValid()) Prerequisites.push_back(EndOfPipeTask);
		for (auto* Queue : Queues)
		{
			auto& Marker = Markers.emplace_back(std::make_unique<FVulkanPayload>(*Queue, Queue->CreateSyncPoint()));
			Marker->CompletionEvent = std::make_unique<FVulkanPayload::FCompletionEvent>();
			Signals.push_back(Marker->GetSyncPoint());
			Prerequisites.push_back(Marker->CompletionEvent->Ready);
		}
		// Install the continuation before dispatch. Rejected payloads also close
		// their events, so the batch remains owned if submission throws.
		auto Complete = [Signals = std::move(Signals), Task = std::move(Task)]() mutable {
			Task(!Signals.empty() && std::ranges::all_of(Signals, &FRHIGPUSyncPointRef::IsComplete));
		};
		// Inline replay can outlive task admission. A worker waiting on a
		// marker that only the replay owner can poll would block shutdown.
		if (IsInRHIThread())
			EndOfPipeTask = Tasks::Launch("Vulkan.EndOfPipe", std::move(Complete), Prerequisites);
		else
			InlineRetirements.push_back({std::move(Prerequisites), std::move(Complete)});
		if (!Markers.empty()) Enqueue(std::move(Markers));
	}

	void FVulkanSubmissionCoordinator::PollInlineEndOfPipe()
	{
		while (!InlineRetirements.empty())
		{
			auto& Front = InlineRetirements.front();
			if (!std::ranges::all_of(Front.Markers, [](const auto& Marker) { return Marker.IsCompleted(); })) break;
			auto Complete = std::move(Front.Complete);
			InlineRetirements.pop_front();
			Complete();
		}
	}

	void FVulkanSubmissionCoordinator::WaitForEndOfPipe()
	{
		if (EndOfPipeTask.IsValid()) require(EndOfPipeTask.Wait());
		PollInlineEndOfPipe();
		require(InlineRetirements.empty());
	}

	void FVulkanSubmissionCoordinator::StartThread()
	{
		CheckRHIExecutionThread();
		require(!Thread);
		auto Candidate = std::make_unique<FSubmissionThread>(*this);
		if (Candidate->Start()) Thread = std::move(Candidate);
	}

	void FVulkanSubmissionCoordinator::StopThread()
	{
		CheckRHIExecutionThread();
		DrainSubmissions();
		Thread.reset();
	}

	void FVulkanSubmissionCoordinator::DrainSubmissions()
	{
		CheckRHIExecutionThread();
		if (Thread) Thread->Wait([] { return false; });
	}

	void FVulkanSubmissionCoordinator::WaitForSubmission(const FVulkanQueue& Queue, const FRHIGPUSyncPointRef& Target)
	{
		CheckRHIExecutionThread();
		if (!Thread) return;
		auto Submitted = [&] {
			const auto Value = FRHIGPUSyncPointBackend::GetPoint(Target).Value;
			return Value && Value <= Queue.GetLastSubmittedTimelineSemaphoreValue();
		};
		if (!Submitted() && !Target.IsRetirementEligible()) Thread->Wait(Submitted);
	}

	FVulkanPayload::FVulkanPayload(FVulkanQueue& InQueue, FRHIGPUSyncPointRef InSyncPoint)
		: Queue(InQueue), SyncPoint(std::move(InSyncPoint))
	{
		require(Queue.Owns(SyncPoint)
			&& SyncPoint.GetState() == ERHIGPUSubmissionState::Pending);
	}

	FVulkanPayload::~FVulkanPayload()
	{
		const auto State = SyncPoint.GetState();
		if (!TimingQueries.empty())
			Queue.GetDevice().GetGPUTimingManager().Discard(TimingQueries);
		if (State == ERHIGPUSubmissionState::Pending)
			for (auto* CommandBuffer : CommandBuffers) CommandBuffer->Retire();
		// Accepted payloads are destroyed by the consumer after native completion,
		// before publishing the queue value. Failed work stays quarantined.
		if (State != ERHIGPUSubmissionState::Failed && State != ERHIGPUSubmissionState::DeviceLost)
			for (auto* Container : DescriptorPoolSetContainers)
				Queue.GetDevice().GetDescriptorPoolsManager().ReleasePoolSet(*Container);
		if (State == ERHIGPUSubmissionState::Pending)
		{
			// Release replay and allocation owners before observers can retire the work.
			Owners.clear();
			Queue.CancelUnsubmitted(*this);
		}
	}

	auto FVulkanPayload::AddSyncPoint(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		CheckRHIExecutionThread();
		// Retain the same logical object, allocating storage before publishing its binding.
		SyncPoints.push_back(Signal);
		if (Queue.Timeline.RegisterSyncPoint(Signal)) return true;
		SyncPoints.pop_back();
		return false;
	}

	auto FVulkanSubmissionCoordinator::CollectPending(std::vector<std::unique_ptr<FVulkanPayload>> Payloads)
		-> std::unique_ptr<FVulkanPlatformCommandBatch>
	{
		// Previously enqueued work precedes the freshly sealed tail on each queue.
		if (!PendingPayloads.empty())
		{
			PendingPayloads.reserve(PendingPayloads.size() + Payloads.size());
			for (auto& Tail : Payloads) Append(std::move(Tail));
			Payloads.clear();
			Payloads.swap(PendingPayloads);
		}
		if (Payloads.empty()) return {};
		return std::make_unique<FVulkanPlatformCommandBatch>(std::move(Payloads));
	}

	void FVulkanSubmissionCoordinator::Submit(FBatches Batches)
	{
		CheckRHIExecutionThread();
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
		for (auto& Batch : Batches)
		{
			auto Owner = std::move(Batch);
			auto& Native = static_cast<FVulkanPlatformCommandBatch&>(*Owner);
			const auto Valid = Native.RecordedAccess.ValidateOwnership(Native.Family);
			requiref(Valid, "{}", Valid.error());
			Native.RecordedAccess.CommitOwnership(Native.Family);
			if (Payloads.empty()) Payloads = std::move(Native.Payloads);
			else Payloads.append_range(std::views::as_rvalue(Native.Payloads));
		}
		if (Payloads.empty()) return;
		Enqueue(std::move(Payloads));
	}

	void FVulkanSubmissionCoordinator::Enqueue(FBatch&& Batch)
	{
		// Track the FIFO tail at handoff, including work still in the inbox.
		// Only the RHI owner reads or writes this reference.
		for (const auto& Payload : Batch) Payload->Queue.LastEnqueued = Payload->SyncPoint;
		if (Thread)
		{
			Thread->Enqueue(std::move(Batch));
			return;
		}
		try
		{
			SubmitQueued(Batch);
			if (HasPendingSubmissions())
				throw std::runtime_error("Vulkan submission closed with a missing producer or dependency cycle.");
		}
		catch (...)
		{
			AbandonSubmissions();
			DiscardQueued();
			throw;
		}
	}

	auto FVulkanSubmissionCoordinator::EnqueueContext(FVulkanCommandListContext& Context) -> FRHIGPUSyncPointRef
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.EnqueueContext");
		CheckRHIExecutionThread();
		Context.FlushValidation();
		Append(Context.Finalize());
		return PendingPayloads.back()->GetSyncPoint();
	}

	auto FVulkanSubmissionCoordinator::Append(std::unique_ptr<FVulkanPayload> Payload) -> void
	{
		require(Payload && &Payload->Queue.GetDevice() == &Device);
		PendingPayloads.push_back(std::move(Payload));
	}

	auto FVulkanSubmissionCoordinator::DiscardPending() -> void
	{
		CheckRHIExecutionThread();
		PendingPayloads.clear();
	}

	auto FVulkanSubmissionCoordinator::FinalizePendingContexts(FVulkanCommandListContext& CallingContext)
		-> std::unique_ptr<FVulkanPlatformCommandBatch>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.FinalizePendingContexts");
		CheckRHIExecutionThread();
		std::vector<std::unique_ptr<FVulkanPayload>> Batch;
		if (CallingContext.HasPendingCommands()) Batch.push_back(CallingContext.Finalize());
		for (const auto& Queue : Device.GetQueueCapabilities().Queues)
			if (auto* Context = Device.GetQueueContext(Queue.Id); Context && Context->HasPendingCommands())
				Batch.push_back(Context->Finalize());
		return CollectPending(std::move(Batch));
	}

	FVulkanFrame::FVulkanFrame(FVulkanDevice& InDevice)
		: Device(InDevice)
	{
		CheckRHIExecutionThread();
	}

	auto FVulkanFrame::Prepare() -> void
	{
		CheckRHIExecutionThread();
		Device.WaitForUses(RetirementUses);
	}

	auto FVulkanFrame::SetRetirementUses(FRHIRetirementPrerequisites Uses) -> void
	{
		CheckRHIExecutionThread();
		RetirementUses = std::move(Uses);
	}
}
