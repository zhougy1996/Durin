#include "VulkanSubmission.h"
#include "Backend/RHICompletionBackend.h"

#include "VulkanCommandBuffer.h"
#include "VulkanCompletion.h"
#include "VulkanDevice.h"
#include "VulkanContext.h"
#include "VulkanQueue.h"
#include "VulkanGPUTiming.h"
#include "VulkanRHIPrivate.h"
#include "Profiling/Profiling.h"

namespace Durin::VulkanRHI
{
	FVulkanPayload::FVulkanPayload(FVulkanQueue& InQueue, FRHIGPUSyncPointRef InSyncPoint)
		: Queue(InQueue), SyncPoint(std::move(InSyncPoint))
	{
		require(Queue.GetCompletionTracker().Owns(SyncPoint)
			&& SyncPoint.GetState() == ERHIGPUSubmissionState::Pending);
	}

	FVulkanPayload::~FVulkanPayload()
	{
		if (!TimingQueries.empty()) Queue.GetDevice().GetGPUTimingManager().Discard(TimingQueries);
		if (SyncPoint.GetState() == ERHIGPUSubmissionState::Pending)
		{
			Queue.GetCompletionTracker().CancelUnsubmitted(SyncPoint);
			for (auto* CommandBuffer : CommandBuffers) CommandBuffer->Retire();
		}
	}

	auto FVulkanPayload::AttachSignal(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		CheckRHIExecutionThread();
		// Retain the same logical object, allocating storage before publishing its binding.
		Signals.push_back(Signal);
		if (FRHIGPUSyncPointBackend::Attach(Signal, SyncPoint)) return true;
		Signals.pop_back();
		return false;
	}

	auto FVulkanSubmissionCoordinator::Submit(std::unique_ptr<FVulkanPayload> Payload) -> FRHIGPUSyncPointRef
	{
		require(Payload);
		const auto SyncPoint = Payload->GetSyncPoint();
		std::vector<std::unique_ptr<FVulkanPayload>> Batch;
		Batch.push_back(std::move(Payload));
		SubmitBatch(std::move(Batch));
		return SyncPoint;
	}

	auto FVulkanSubmissionCoordinator::SubmitBatch(std::vector<std::unique_ptr<FVulkanPayload>> Payloads) -> void
	{
		CheckRHIExecutionThread();
		if (auto Batch = CollectPending(std::move(Payloads))) SubmitOrdered(Batch->Payloads);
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

	void FVulkanPlatformCommandBatch::ReplayAccess()
	{
		const auto Valid = RecordedAccess.ValidateOwnership(Family);
		requiref(Valid, "{}", Valid.error());
		RecordedAccess.CommitOwnership(Family);
	}

	void FVulkanSubmissionCoordinator::Submit(FBatches Batches)
	{
		CheckRHIExecutionThread();
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
		for (auto& Batch : Batches)
		{
			auto& Native = static_cast<FVulkanPlatformCommandBatch&>(*Batch);
			Native.ReplayAccess();
			if (Payloads.empty()) Payloads = std::move(Native.Payloads);
			else Payloads.append_range(std::views::as_rvalue(Native.Payloads));
		}
		SubmitOrdered(Payloads);
	}

	void FVulkanSubmissionCoordinator::SubmitOrdered(std::vector<std::unique_ptr<FVulkanPayload>>& Payloads)
	{
		std::vector<FVulkanPayload*> Views;
		for (const auto& Payload : Payloads) Views.push_back(Payload.get());
		const auto Order = BuildSubmissionOrder(Views);
		std::vector<std::unique_ptr<FVulkanPayload>> Ordered;
		Ordered.reserve(Order.size());
		for (size_t Index : Order) Ordered.push_back(std::move(Payloads[Index]));
		SubmitNative(Ordered);
	}

	auto FVulkanSubmissionCoordinator::BuildSubmissionOrder(const std::vector<FVulkanPayload*>& Payloads)
		-> std::vector<size_t>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.BuildOrder");
		// Build the entire dependency order before accepting any native work.
		// Enqueue order supplies FIFO edges. Logical signals may alias the same
		// producer and have no numeric timeline coordinate at this point.
		std::unordered_map<const FRHIGPUReservationState*, size_t> Producers;
		std::unordered_map<FVulkanQueue*, size_t> Tails;
		std::vector<std::vector<size_t>> Dependencies(Payloads.size());
		for (size_t Index = 0; Index < Payloads.size(); ++Index)
		{
			auto* Payload = Payloads[Index];
			require(Payload && Device.FindQueue(Payload->Queue.GetId()) == &Payload->Queue);
			const auto& Signal = Payload->SyncPoint;
			if (!Payload->Queue.GetCompletionTracker().Owns(Signal)
				|| Signal.GetState() != ERHIGPUSubmissionState::Pending
				|| FRHIGPUSyncPointBackend::GetPoint(Signal).Value != 0
				|| !Producers.emplace(FRHIGPUSyncPointBackend::GetReservation(Signal).get(), Index).second)
				throw std::runtime_error("Vulkan submission requires distinct unassigned queue producers.");
			auto [It, First] = Tails.try_emplace(&Payload->Queue, Index);
			if (!First) Dependencies[Index].push_back(std::exchange(It->second, Index));
		}
		for (size_t Index = 0; Index < Payloads.size(); ++Index)
		{
			const auto* Payload = Payloads[Index];
			for (const auto& Wait : Payload->CompletionWaits)
			{
				auto* Producer = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(Wait).Queue);
				if (!Producer || !Producer->GetCompletionTracker().Owns(Wait))
					throw std::runtime_error("Vulkan batch dependency has foreign completion authority.");
				const auto State = Wait.GetState();
				if (State == ERHIGPUSubmissionState::Submitted || State == ERHIGPUSubmissionState::Complete) continue;
				if (State != ERHIGPUSubmissionState::Pending)
					throw std::runtime_error("Vulkan batch dependency cannot complete successfully.");
				const auto It = Producers.find(FRHIGPUSyncPointBackend::GetReservation(Wait).get());
				if (It == Producers.end())
					throw std::runtime_error("Vulkan batch is missing an unsubmitted producer.");
				Dependencies[Index].push_back(It->second);
			}
		}
		std::vector<size_t> Order;
		std::vector<bool> Scheduled(Payloads.size(), false);
		Order.reserve(Payloads.size());
		while (Order.size() != Payloads.size())
		{
			const auto Before = Order.size();
			for (size_t Index = 0; Index < Payloads.size(); ++Index)
				if (!Scheduled[Index] && std::ranges::all_of(Dependencies[Index],
					[&](size_t Producer) { return Scheduled[Producer]; }))
				{
					Scheduled[Index] = true;
					Order.push_back(Index);
				}
			if (Order.size() == Before)
				throw std::runtime_error("Vulkan submission batch contains a dependency cycle.");
		}
		return Order;
	}

	auto FVulkanSubmissionCoordinator::TrySubmitPendingAllocation(
		const std::weak_ptr<void>& Owner, const FRHIGPUSyncPointRef& LatestUse) -> bool
	{
		CheckRHIExecutionThread();
		const auto Retained = Owner.lock();
		if (!Retained || LatestUse.GetState() != ERHIGPUSubmissionState::Pending) return false;
		std::unordered_set<FVulkanPayload*> Required;
		const auto Latest = FRHIGPUSyncPointBackend::GetReservation(LatestUse);
		bool bIncludesLatest = false;
		for (const auto& Payload : PendingPayloads)
			if (Payload->AllocationOwners.contains(Retained))
			{
				Required.insert(Payload.get());
				bIncludesLatest |= FRHIGPUSyncPointBackend::GetReservation(Payload->SyncPoint) == Latest;
			}
		// Never submit a lease still used by an open recording.
		if (!bIncludesLatest) return false;

		// Close over wait producers and their queue prefixes without reordering them.
		std::vector<FVulkanPayload*> Work(Required.begin(), Required.end());
		for (size_t Index = 0; Index < Work.size(); ++Index)
		{
			const auto* Payload = Work[Index];
			bool bBefore = true;
			for (const auto& Candidate : PendingPayloads)
			{
				if (Candidate.get() == Payload) bBefore = false;
				const bool bEarlier = bBefore && &Candidate->Queue == &Payload->Queue;
				const bool bProducer = std::ranges::any_of(Payload->CompletionWaits, [&](const auto& Wait) {
					return FRHIGPUSyncPointBackend::GetReservation(Wait)
						== FRHIGPUSyncPointBackend::GetReservation(Candidate->SyncPoint);
				});
				if ((bEarlier || bProducer) && Required.insert(Candidate.get()).second)
					Work.push_back(Candidate.get());
			}
		}
		std::vector<FVulkanPayload*> Selected;
		for (const auto& Payload : PendingPayloads)
			if (Required.contains(Payload.get())) Selected.push_back(Payload.get());
		std::vector<size_t> Order;
		try { Order = BuildSubmissionOrder(Selected); }
		catch (const std::runtime_error&) { return false; }
		// Allocate every container before transferring ownership. Unrelated pending
		// work stays queued; native failures retain the ordinary quarantine contract.
		std::vector<std::unique_ptr<FVulkanPayload>> Batch;
		Batch.reserve(Order.size());
		for (size_t Index : Order)
		{
			const auto It = std::ranges::find_if(PendingPayloads, [&](const auto& Payload) {
				return Payload.get() == Selected[Index];
			});
			Batch.push_back(std::move(*It));
		}
		std::erase_if(PendingPayloads, [](const auto& Payload) { return !Payload; });
		SubmitNative(Batch);
		return true;
	}

	auto FVulkanSubmissionCoordinator::SubmitNative(std::span<std::unique_ptr<FVulkanPayload>> Ordered) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.SubmitNative");
		CheckRHIExecutionThread();
		std::vector<FVulkanPayload*> Native;
		Native.reserve(Ordered.size());
		// Preflight proved same-queue waits are satisfied by FIFO. Only native
		// waits need a new fence group or an already submitted producer.
		for (const auto& Payload : Ordered)
			std::erase_if(Payload->CompletionWaits, [&](const auto& Wait) {
				return FRHIGPUSyncPointBackend::GetPoint(Wait).Queue == Payload->Queue.GetId();
			});
		while (!Ordered.empty())
		{
			auto& Queue = Ordered.front()->Queue;
			Native.clear();
			// Never extend an earlier fence across a new wait. Each payload keeps its own signals.
			for (const auto& Payload : Ordered)
			{
				if (&Payload->Queue != &Queue || (!Native.empty()
					&& (!Payload->CompletionWaits.empty() || !Payload->WaitSemaphores.empty()))) break;
				Native.push_back(Payload.get());
			}
			const auto Group = Ordered.first(Native.size());
			try { Queue.SubmitPayloads(Native); }
			catch (...)
			{
				// An ambiguous native failure transfers the whole group into quarantine.
				if (Native.empty()) for (auto& Payload : Group) Payload.release();
				throw;
			}
			for (auto& Payload : Group) Payload.release();
			for (auto* Payload : Native) Device.GetGPUTimingManager().MarkSubmitted(Payload->TimingQueries);
			Ordered = Ordered.subspan(Group.size());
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

	auto FVulkanSubmissionCoordinator::SubmitPendingContexts(FVulkanCommandListContext* CallingContext) -> void
	{
		if (auto* Immediate = Device.GetImmediateContext()) Immediate->FlushValidation();
		if (auto Batch = FinalizePendingContexts(CallingContext)) SubmitOrdered(Batch->Payloads);
	}

	auto FVulkanSubmissionCoordinator::FinalizePendingContexts(FVulkanCommandListContext* CallingContext)
		-> std::unique_ptr<FVulkanPlatformCommandBatch>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.FinalizePendingContexts");
		CheckRHIExecutionThread();
		std::vector<std::unique_ptr<FVulkanPayload>> Batch;
		if (CallingContext && CallingContext->HasPendingCommands()) Batch.push_back(CallingContext->Finalize());
		for (const auto& Queue : Device.GetQueueCapabilities().Queues)
			if (auto* Context = Device.GetQueueContext(Queue.Id); Context && Context->HasPendingCommands())
				Batch.push_back(Context->Finalize());
		return CollectPending(std::move(Batch));
	}

	auto FVulkanSubmissionCoordinator::GetAllocationUses(const std::shared_ptr<void>& Owner) const -> FRHIRetirementPrerequisites
	{
		CheckRHIExecutionThread();
		FRHIRetirementPrerequisites Uses;
		for (const auto& Queue : Device.GetQueueCapabilities().Queues)
			Device.FindQueue(Queue.Id)->GetCompletionTracker().AppendAllocationUses(Owner, Uses);
		return Uses;
	}

	auto FVulkanSubmissionCoordinator::WaitForAllocation(const std::weak_ptr<void>& Owner) -> void
	{
		CheckRHIExecutionThread();
		if (auto Retained = Owner.lock())
		{
			const auto Uses = GetAllocationUses(Retained);
			requiref(!Uses.GetSyncPoints().empty(), "Allocation is still owned by an unsubmitted recording.");
			Device.WaitForUses(Uses);
		}
		requiref(Owner.expired(), "Allocation is still owned outside completed submissions.");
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
