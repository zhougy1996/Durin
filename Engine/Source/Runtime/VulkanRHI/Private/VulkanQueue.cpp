#include "RenderTracing.h"
#include "VulkanQueue.h"
#include "RHICommandList.h"

#include "Backend/RHICompletionBackend.h"

#include "VulkanDevice.h"
#include "VulkanCommandBuffer.h"
#include "VulkanDiagnostics.h"
#include "VulkanMemory.h"
#include "VulkanGPUTiming.h"
#include "VulkanSubmission.h"
#include "VulkanSubmitPlan.h"
#include "VulkanRHIPrivate.h"
#include "Profiling/Profiling.h"

namespace Durin::VulkanRHI
{

	FVulkanQueue::FVulkanQueue(FVulkanDevice* InDevice, uint32 InFamilyIndex,
		uint32 InQueueIndex, FRHIQueueId InId)
		: FamilyIndex(InFamilyIndex)
		, QueueIndex(InQueueIndex)
		, Device(InDevice)
		, Id(InId)
		, Timeline(InId)
	{
		Queue = Device->GetHandle().getQueue(FamilyIndex, QueueIndex);
		if (Device->SupportsTimelineSemaphores())
		{
			vk::SemaphoreTypeCreateInfo TypeInfo(vk::SemaphoreType::eTimeline, 0);
			vk::SemaphoreCreateInfo Info;
			Info.setPNext(&TypeInfo);
			TimelineSemaphore = Device->GetHandle().createSemaphore(Info);
		}
	}

	FVulkanQueue::~FVulkanQueue()
	{
		if (TimelineSemaphore) Device->GetHandle().destroySemaphore(TimelineSemaphore);
	}

	auto FVulkanQueue::AcquireCommandBufferPool(vk::CommandBufferLevel Level) -> FVulkanCommandBufferPool&
	{
		require(IsInRHIExecutionThread() || IsExecutingRHICommands());
		{
			std::lock_guard Lock(CommandPoolMutex);
			auto& Head = FreePools(Level);
			if (Head)
			{
				auto* Pool = Head;
				Head = std::exchange(Pool->NextFreePool, nullptr);
				Pool->bLeased = true;
				return *Pool;
			}
		}

		// Native allocation on one worker must not block other pool borrowers.
		auto Pool = std::make_unique<FVulkanCommandBufferPool>(*Device, Level);
		Pool->CreatePool(FamilyIndex);
		Pool->bLeased = true;
		std::lock_guard Lock(CommandPoolMutex);
		return *CommandPools.emplace_back(std::move(Pool));
	}

	auto FVulkanQueue::ReleaseCommandBufferPool(FVulkanCommandBufferPool& Pool) -> void
	{
		std::lock_guard Lock(CommandPoolMutex);
		require(Pool.bLeased);
		Pool.bLeased = false;
		Pool.NextFreePool = std::exchange(FreePools(Pool.GetLevel()), &Pool);
	}

	struct FVulkanSubmitInfoStorage
	{
		std::vector<vk::CommandBuffer> CmdBuffers;
		std::vector<vk::Semaphore> WaitSemaphores;
		std::vector<vk::Semaphore> SignalSemaphores;
		std::vector<vk::PipelineStageFlags> WaitStages;
		std::vector<uint64> WaitValues;
		std::vector<uint64> SignalValues;
		vk::TimelineSemaphoreSubmitInfo TimelineInfo;
		FVulkanPayload* Tail = nullptr;
		std::vector<FRHIGPUSyncPointRef> Aliases;

		auto MakeInfo(vk::Semaphore Timeline, uint64 Value) -> vk::SubmitInfo
		{
			vk::SubmitInfo Info;
			Info.setWaitDstStageMask(WaitStages).setWaitSemaphores(WaitSemaphores);
			Info.setCommandBuffers(CmdBuffers);
			if (Timeline)
			{
				SignalValues.resize(SignalSemaphores.size(), 0);
				SignalSemaphores.push_back(Timeline);
				SignalValues.push_back(Value);
				TimelineInfo.setWaitSemaphoreValues(WaitValues).setSignalSemaphoreValues(SignalValues);
				Info.setPNext(&TimelineInfo);
			}
			Info.setSignalSemaphores(SignalSemaphores);
			return Info;
		}
	};

	void FVulkanQueue::ReportDepth(size_t Depth, bool Abandon)
	{
		if (Depth == ReportedDepth) return;
		using EStall = IVulkanSubmissionObserver::EStall;
		const auto Event = Depth ? (ReportedDepth ? EStall::Grow : EStall::Park)
			: (Abandon ? EStall::Abandon : EStall::Wake);
		ReportedDepth = Depth;
		DURIN_RENDER_TRACE(RHISubmission, RenderTracing::NativeQueueDepth(Id.Index, Depth, Abandon));
		if (auto* Observer = Device->GetSubmissionObserver())
			Observer->OnQueueStall(Id, Event, Depth, IVulkanSubmissionObserver::FClock::now());
	}

	void FVulkanQueue::CollectReady(std::vector<std::unique_ptr<FVulkanPayload>>& Batch)
	{
		// Only earlier signals in this queue's current group can satisfy a
		// pending wait. Other queues must have published native acceptance.
		std::unordered_set<const FRHIGPUSyncPoint*> Signals;
		while (!PendingSubmission.empty())
		{
			auto& Payload = PendingSubmission.front();
			for (; NextWait < Payload->CompletionWaits.size(); ++NextWait)
			{
				const auto& Wait = Payload->CompletionWaits[NextWait];
				auto* Producer = Device->FindQueue(FRHIGPUSyncPointBackend::GetPoint(Wait).Queue);
				if (!Producer || !Producer->Owns(Wait))
					throw std::runtime_error("Vulkan queue dependency has foreign completion authority.");
				const auto State = Wait.GetState();
				if (State == ERHIGPUSubmissionState::Pending)
				{
					if (Producer != this) return;
					if (!Signals.contains(Wait.GetReference()))
					{
						if (!Batch.empty()) return;
						throw std::runtime_error("Vulkan queue cannot wait on a later or missing local signal.");
					}
				}
				else if (State != ERHIGPUSubmissionState::Submitted && State != ERHIGPUSubmissionState::Complete)
					throw std::runtime_error("Vulkan queue dependency cannot complete successfully.");
				ReportDepth(0);
			}

			auto AddSignal = [&](const FRHIGPUSyncPointRef& Signal) {
				if (!Owns(Signal) || Signal.GetState() != ERHIGPUSubmissionState::Pending
					|| !Signals.insert(Signal.GetReference()).second)
					throw std::runtime_error("Vulkan submission requires distinct unassigned queue signals.");
			};
			AddSignal(Payload->SyncPoint);
			for (const auto& Alias : Payload->SyncPoints) AddSignal(Alias);
			Batch.push_back(std::move(Payload));
			PendingSubmission.pop_front();
			NextWait = 0;
			// A native fence covers the whole call. End a MoltenVK group at
			// its marker so later work cannot delay this retirement boundary.
			if (NeedsSubmitFence(*Batch.back())) break;
		}
	}

	bool FVulkanQueue::NeedsSubmitFence(const FVulkanPayload& Payload) const
	{
		return !TimelineSemaphore || (Payload.CompletionEvent && Device->RequiresEndOfPipeFence());
	}

	auto FVulkanQueue::SubmitPayloads(std::span<std::unique_ptr<FVulkanPayload>> Payloads) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.SubmitPayloads");
		check(IsInRHIExecutionThread() || FVulkanSubmissionCoordinator::IsSubmissionThread(*Device));
		check(!Payloads.empty());
		// The interrupt thread can close admission after queue-head collection.
		if (bFailed) throw std::runtime_error("Vulkan queue failed before native submission.");
		std::vector<FVulkanSubmitInfoStorage> SubmitInfoStorages;
		SubmitInfoStorages.reserve(Payloads.size());

		std::vector<vk::SubmitInfo> SubmitInfos;
		SubmitInfos.reserve(Payloads.size());

		PendingInterrupt.Reserve();
		// Keep native values private until acceptance. Failed preparation
		// leaves the recordings unassigned and creates no timeline gaps.
		const uint64 Base = LastSubmittedValue.load(std::memory_order_relaxed);
		require(Payloads.size() < UINT64_MAX - Base);
		FVulkanSubmitPlan Plan(TimelineSemaphore && Device->UseMinimalSubmits());
		for (const auto& Payload : Payloads)
		{
			requiref(&Payload->Queue == this, "A Vulkan payload must submit on its owning physical queue.");
			Plan.BeginPayload();
			for (const auto& SyncPoint : Payload->CompletionWaits)
			{
				const auto Point = FRHIGPUSyncPointBackend::GetPoint(SyncPoint);
				auto* Producer = Device->FindQueue(Point.Queue);
				if (Producer == this) continue; // FIFO order was validated before native submission.
				const auto Status = SyncPoint.GetState();
				requiref(Producer && Producer->Owns(SyncPoint)
					&& (Status == ERHIGPUSubmissionState::Submitted || Status == ERHIGPUSubmissionState::Complete),
					"Cross-queue waits require an accepted producer on this device.");
				requiref(TimelineSemaphore && Producer->GetTimelineSemaphore(), "Cross-queue waits require timeline semaphores.");
				Plan.AddWait(Point);
			}
			const bool Start = Plan.FinishPayload({
				.HasCommands = !Payload->CommandBuffers.empty(),
				.BinarySemaphore = !Payload->WaitSemaphores.empty() || !Payload->SignalSemaphores.empty(),
				.Signal = Payload->bRequiresSignal || !Payload->SyncPoints.empty(),
				.TimingEnd = !Payload->TimingQueries.empty()});
			if (Start)
			{
				auto& Storage = SubmitInfoStorages.emplace_back();
				std::ranges::transform(Payload->WaitSemaphores, std::back_inserter(Storage.WaitSemaphores), &FVulkanSemaphore::GetHandle);
				Storage.WaitStages = Payload->WaitFlags;
				Storage.WaitValues.resize(Storage.WaitSemaphores.size(), 0);
				for (const auto& Point : Plan.PendingWaits())
				{
					Storage.WaitSemaphores.push_back(Device->FindQueue(Point.Queue)->GetTimelineSemaphore());
					Storage.WaitValues.push_back(Point.Value);
					Storage.WaitStages.push_back(vk::PipelineStageFlagBits::eAllCommands);
				}
				std::ranges::transform(Payload->SignalSemaphores, std::back_inserter(Storage.SignalSemaphores), &FVulkanSemaphore::GetHandle);
			}
			auto& Storage = SubmitInfoStorages.back();
			if (Storage.Tail)
			{
				// Registration and ownership stay on the original payloads. Collect
				// references before submit so publication never allocates or rebinds.
				check(Storage.Tail->SyncPoints.empty());
				Storage.Tail->bEndsSubmit = false;
				Storage.Aliases.push_back(Storage.Tail->SyncPoint);
				Storage.Aliases.append_range(Payload->SyncPoints);
			}
			Storage.Tail = Payload.get();
			Payload->TimelineSemaphoreValue = Base + SubmitInfoStorages.size();
			std::ranges::transform(Payload->CommandBuffers, std::back_inserter(Storage.CmdBuffers), &FVulkanCommandBuffer::GetHandle);
		}

		// Bind pointers only after all command buffer and semaphore lists are final.
		for (auto& Storage : SubmitInfoStorages)
			SubmitInfos.push_back(Storage.MakeInfo(TimelineSemaphore, Storage.Tail->TimelineSemaphoreValue));

		auto& TailPayload = *Payloads.back();
		if (NeedsSubmitFence(TailPayload))
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.AllocateFence");
			TailPayload.Fence = Device->GetFenceManager().AllocateFence(false);
		}
		try
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.QueueSubmit");
			auto* Observer = Device->GetSubmissionObserver();
			using FClock = IVulkanSubmissionObserver::FClock;
			const auto Begin = Observer ? FClock::now() : FClock::time_point{};
			Queue.submit(SubmitInfos, TailPayload.Fence ? TailPayload.Fence->GetHandle() : vk::Fence{});
			if (Observer)
				Observer->OnSubmit(Id, Payloads.front()->TimelineSemaphoreValue, SubmitInfos, Begin, FClock::now());
			DURIN_RENDER_TRACE(RHISubmission, RenderTracing::NativeSubmit(static_cast<uint32>(Payloads.size())));
		}
		catch (const vk::SystemError& Error)
		{
			FailSubmission(Error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost));
			PendingInterrupt.Enqueue(Payloads);
			throw;
		}
		catch (...)
		{
			FailSubmission();
			PendingInterrupt.Enqueue(Payloads);
			throw;
		}
		for (const auto& Payload : Payloads)
		{
			std::ranges::for_each(Payload->CommandBuffers, &FVulkanCommandBuffer::SetSubmitted);
			if (!Payload->TimingQueries.empty())
				Device->GetGPUTimingManager().MarkSubmitted(Payload->TimingQueries, Payload->TimelineSemaphoreValue);
		}
		{
			std::lock_guard Lock(SubmissionMutex);
			if (!bFailed)
			{
				for (const auto& Storage : SubmitInfoStorages)
				{
					const auto& Tail = *Storage.Tail;
					const auto& Additional = Storage.Aliases.empty() ? Tail.SyncPoints : Storage.Aliases;
					require(Timeline.MarkSubmittedInOrder(Tail.SyncPoint, Tail.TimelineSemaphoreValue, Additional));
				}
				LastAssignedSyncPoint = Payloads.back()->SyncPoint;
			}
		}
		// Once the watermark is visible, even a native-only waiter can
		// consume the corresponding payload without a second handoff.
		const auto Value = Payloads.back()->TimelineSemaphoreValue;
		const bool Wake = PendingInterrupt.Enqueue(Payloads);
		if (bFailed) return false;
		LastSubmittedValue = Value;
		return Wake;
	}

	auto FVulkanQueue::GetHandle() const -> vk::Queue
	{
		return Queue;
	}

	auto FVulkanQueue::GetFamilyIndex() const -> uint32
	{
		return FamilyIndex;
	}

	auto FVulkanQueue::CreateSyncPoint() -> FRHIGPUSyncPointRef
	{
		auto Signal = Timeline.CreateSyncPoint();
		require(Signal);
		return Signal;
	}

	auto FVulkanQueue::CancelUnsubmitted(const FVulkanPayload& Payload) -> void
	{
		CheckRHIExecutionThread();
		std::lock_guard Lock(SubmissionMutex);
		if (bFailed) return;
		require(Timeline.Cancel(Payload.SyncPoint));
		for (const auto& Point : Payload.SyncPoints) require(Timeline.Cancel(Point));
	}

	auto FVulkanQueue::GetLastAssignedSyncPoint() const -> FRHIGPUSyncPointRef
	{
		std::lock_guard Lock(SubmissionMutex);
		return LastAssignedSyncPoint;
	}

	void FVulkanQueue::FPayloadQueue::Reserve()
	{
		if (Free == Tail.load(std::memory_order_acquire))
			Free = &Storage.emplace_back(FNode{nullptr, Free});
	}

	bool FVulkanQueue::FPayloadQueue::Enqueue(std::span<std::unique_ptr<FVulkanPayload>> Payloads)
	{
		auto* Node = Free;
		Free = Node->Next;
		Node->Next = nullptr;
		Node->First = Payloads.front().get();
		for (size_t Index = 1; Index < Payloads.size(); ++Index)
			Payloads[Index - 1]->NextInterrupt = Payloads[Index].get();
		for (auto& Payload : Payloads) Payload.release();
		Head->Next = Node;
		Head = Node;
		return Count.fetch_add(Payloads.size(), std::memory_order_release) == 0;
	}

	FVulkanPayload* FVulkanQueue::FPayloadQueue::Peek() const
	{
		if (!Count.load(std::memory_order_acquire)) return nullptr;
		return Tail.load(std::memory_order_relaxed)->Next->First;
	}

	FVulkanPayload* FVulkanQueue::FPayloadQueue::Pop()
	{
		auto* Node = Tail.load(std::memory_order_relaxed)->Next;
		auto* Payload = Node->First;
		Node->First = Payload->NextInterrupt;
		// Keep the drained node as sentinel until its successor is drained.
		if (!Node->First) Tail.store(Node, std::memory_order_release);
		Count.fetch_sub(1, std::memory_order_relaxed);
		return Payload;
	}

	auto FVulkanQueue::FailSubmission(bool bDeviceLost) -> void
	{
		std::scoped_lock Lock(SubmissionMutex, PublicationMutex);
		if (bFailed) return;
		Timeline.Fail(bDeviceLost);
		bFailed = true;
		Published.notify_one();
	}

	auto FVulkanQueue::ReleaseAfterDeviceStopped() -> void
	{
		CheckRHIExecutionThread();
		// Teardown is not successful completion. Command buffers remain in their
		// owning pool; quarantined fences are destroyed without reuse or reset.
		Timeline.Fail();
		while (PendingInterrupt.Peek())
		{
			auto* Payload = PendingInterrupt.Pop();
			if (Payload->Fence) Device->GetFenceManager().DestroyFenceAfterDeviceStopped(Payload->Fence);
			delete Payload;
		}
		// Failed recordings never return to the free list. Drop their pins
		// while the deletion queue and every physical queue are still alive.
		for (auto& Pool : CommandPools)
			for (auto& Buffer : Pool->CmdBuffers) Buffer->ReleasePipelines();
	}

	auto FVulkanQueue::ProcessInterruptQueue() -> FPendingWait
	{
		if (bFailed) return {};
		auto* Payload = PendingInterrupt.Peek();
		if (!Payload) return {};
		uint64 Completed = UINT64_MAX;
		if (const auto Semaphore = TimelineSemaphore)
			Completed = Device->GetGpuProperties().apiVersion >= VK_API_VERSION_1_2
				? Device->GetHandle().getSemaphoreCounterValue(Semaphore)
				: Device->GetHandle().getSemaphoreCounterValueKHR(Semaphore);
		while (Payload)
		{
			const auto Token = Payload->TimelineSemaphoreValue;
			if (Token > Completed) return {Token};
			if (Payload->Fence && !Device->GetFenceManager().IsFenceSignaled(Payload->Fence))
				return {Token, Payload->Fence};
			if (!Payload->TimingQueries.empty()
				&& !Device->GetGPUTimingManager().ResolveCompleted(Payload->TimingQueries)) return {Token};

			// Publish only after releasing every owner. No queue lock spans destructors.
			if (bFailed) return {};
			// Signal after publication and outside the queue lock, even on failure.
			auto Completion = std::move(Payload->CompletionEvent);
			const bool Publish = Payload->bEndsSubmit;
			check(!Completion || Publish);
			const auto Signal = Payload->SyncPoint;
			PendingInterrupt.Pop();
			for (auto* Buffer : Payload->CommandBuffers) Buffer->Retire();
			if (Payload->Fence) Device->GetFenceManager().ReleaseFence(Payload->Fence);
			delete Payload;
			Payload = PendingInterrupt.Peek();
			// All aliases share one watermark. Release every owner before exposing it.
			if (!Publish) continue;

			std::lock_guard Lock(PublicationMutex);
			if (bFailed) return {};
			require(Timeline.ObserveCompletedInOrder(Signal));
			Published.notify_one();
		}
		return {};
	}

	bool FVulkanQueue::WaitForPublication(uint64 Token, uint64 Timeout)
	{
		if (Timeline.GetCompletedValue() >= Token) return true;
		std::unique_lock Lock(PublicationMutex);
		auto Done = [&] { return Timeline.GetCompletedValue() >= Token || bFailed.load(); };
		if (Done()) return true;
		if (!Timeout) return false;
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.WaitInterrupt");
		const auto Start = std::chrono::steady_clock::now();
		if (Timeout == UINT64_MAX) Published.wait(Lock, Done);
		else Published.wait_for(Lock, std::chrono::nanoseconds(std::min<uint64>(Timeout, INT64_MAX / 2)), Done);
		const bool Ready = Done();
		Lock.unlock();
		const auto End = std::chrono::steady_clock::now();
		GVulkanMemoryBaselineTracker.RecordFrameFenceWait(std::chrono::duration_cast<std::chrono::nanoseconds>(End - Start).count());
		if (auto* Observer = Device->GetSubmissionObserver())
			Observer->OnWait(IVulkanSubmissionObserver::EWait::Publication, Start, End);
		return Ready;
	}

	auto FVulkanQueue::WaitNative(FPendingWait Next, uint64 Timeout) -> bool
	{
		const auto Start = std::chrono::steady_clock::now();
		const bool Complete = [&] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.WaitNative");
			if (Next.Fence) return Device->GetFenceManager().WaitForFence(Next.Fence, Timeout);
			// A fallback fence can be signaled while timestamps are still pending.
			if (!TimelineSemaphore) return true;
			vk::SemaphoreWaitInfo Info;
			Info.setSemaphores(TimelineSemaphore).setValues(Next.Token);
			const auto Result = Device->GetGpuProperties().apiVersion >= VK_API_VERSION_1_2
				? Device->GetHandle().waitSemaphores(Info, Timeout)
				: Device->GetHandle().waitSemaphoresKHR(Info, Timeout);
			return Result == vk::Result::eSuccess;
		}();
		const auto End = std::chrono::steady_clock::now();
		GVulkanMemoryBaselineTracker.RecordFrameFenceWait(std::chrono::duration_cast<std::chrono::nanoseconds>(End - Start).count());
		if (auto* Observer = Device->GetSubmissionObserver())
			Observer->OnWait(IVulkanSubmissionObserver::EWait::Native, Start, End);
		return Complete;
	}

	auto FVulkanQueue::WaitForSyncPoint(const FRHIGPUSyncPointRef& SyncPoint,
		uint64 TimeoutNanoseconds) -> ERHIGPUWaitResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.WaitForSyncPoint");
		CheckRHIExecutionThread();
		if (!Timeline.Owns(SyncPoint)) return ERHIGPUWaitResult::Invalid;
		// A finite wait cannot spend an unbounded interval joining the driver.
		if (TimeoutNanoseconds == UINT64_MAX)
			Device->GetSubmissionCoordinator().WaitForSubmission(*this, SyncPoint);
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("queue={} token={}",
			FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue.Index,
			FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Value));
		try
		{
			const bool bInterrupt = Device->UsesInterruptThread();
			auto Next = bInterrupt ? FPendingWait{} : ProcessInterruptQueue();
			auto State = SyncPoint.GetState();
			const auto Token = FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Value;
			const auto Start = std::chrono::steady_clock::now();
			while (State == ERHIGPUSubmissionState::Submitted)
			{
				uint64 Remaining = TimeoutNanoseconds;
				if (Remaining != UINT64_MAX)
				{
					const auto Elapsed = static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - Start).count());
					if (Elapsed >= Remaining) return ERHIGPUWaitResult::Timeout;
					Remaining -= Elapsed;
				}
				if (bInterrupt)
				{
					if (!WaitForPublication(Token, Remaining)) return ERHIGPUWaitResult::Timeout;
				}
				else
				{
					// A native wake can precede counter or timestamp availability.
					// Inline execution owns retirement until the sync point is published.
					// Keep an exact timeline wait across a long prefix. A blocked
					// head fence takes precedence even after the target signals.
					if (!WaitNative({Token, Next.Fence}, Remaining)) return ERHIGPUWaitResult::Timeout;
					Next = ProcessInterruptQueue();
				}
				State = SyncPoint.GetState();
				if (!bInterrupt && State == ERHIGPUSubmissionState::Submitted) std::this_thread::yield();
			}
			switch (State)
			{
			case ERHIGPUSubmissionState::Complete: return ERHIGPUWaitResult::Complete;
			case ERHIGPUSubmissionState::Pending: return ERHIGPUWaitResult::Pending;
			case ERHIGPUSubmissionState::Canceled: return ERHIGPUWaitResult::Canceled;
			case ERHIGPUSubmissionState::Failed: return ERHIGPUWaitResult::Failed;
			case ERHIGPUSubmissionState::DeviceLost: return ERHIGPUWaitResult::DeviceLost;
			default: return ERHIGPUWaitResult::Invalid;
			}
		}
		catch (const vk::SystemError& Error)
		{
			const bool bDeviceLost = Error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost);
			FailSubmission(bDeviceLost);
			return bDeviceLost ? ERHIGPUWaitResult::DeviceLost : ERHIGPUWaitResult::Failed;
		}
	}

	void FVulkanQueue::WaitForSubmission()
	{
		CheckRHIExecutionThread();
		if (!LastEnqueued) return;
		Device->GetSubmissionCoordinator().WaitForSubmission(*this, LastEnqueued);
		if (bFailed) throw std::runtime_error("Cannot present on a failed Vulkan queue.");
	}

	void FVulkanQueue::WaitForAll()
	{
		CheckRHIExecutionThread();
		if (!LastEnqueued || bFailed) return;
		const auto Tail = LastEnqueued;
		const auto Result = WaitForSyncPoint(Tail, UINT64_MAX);
		require(Result == ERHIGPUWaitResult::Complete || bFailed);
	}

	auto FVulkanQueue::GetPendingSubmissionCount() const -> uint64
	{
		CheckRHIExecutionThread();
		return PendingInterrupt.Count.load();
	}
} // namespace Durin::VulkanRHI
