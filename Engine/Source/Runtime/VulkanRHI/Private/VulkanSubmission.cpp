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
			for (auto* CommandBuffer : CommandBuffers) CommandBuffer->Reset();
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
		SubmitFinalizedBatch(CollectPending(std::move(Payloads)));
	}

	auto FVulkanSubmissionCoordinator::CollectPending(std::vector<std::unique_ptr<FVulkanPayload>> Payloads)
		-> std::unique_ptr<FVulkanPlatformCommandBatch>
	{
		Payloads.reserve(Payloads.size() + PendingPayloads.size());
		for (auto& Pending : PendingPayloads) Payloads.push_back(std::move(Pending));
		PendingPayloads.clear();
		if (Payloads.empty()) return {};
		return std::make_unique<FVulkanPlatformCommandBatch>(std::move(Payloads));
	}

	auto FVulkanSubmissionCoordinator::SubmitFinalizedBatch(std::unique_ptr<FVulkanPlatformCommandBatch> Batch) -> void
	{
		CheckRHIExecutionThread();
		if (!Batch) return;
		auto& Payloads = Batch->Payloads;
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
		// Queue-local reservations also impose edges, even without explicit waits.
		std::vector<std::vector<size_t>> Dependencies(Payloads.size());
		for (size_t Index = 0; Index < Payloads.size(); ++Index)
		{
			const auto& Payload = Payloads[Index];
			require(Payload && Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(Payload->SyncPoint).Queue) == &Payload->Queue
				&& Payload->Queue.GetCompletionTracker().Owns(Payload->SyncPoint)
				&& Payload->SyncPoint.GetState() == ERHIGPUSubmissionState::Pending);
			for (size_t Earlier = 0; Earlier < Payloads.size(); ++Earlier)
				if (Payloads[Earlier] && &Payloads[Earlier]->Queue == &Payload->Queue
					&& FRHIGPUSyncPointBackend::GetPoint(Payloads[Earlier]->SyncPoint).Value < FRHIGPUSyncPointBackend::GetPoint(Payload->SyncPoint).Value)
					Dependencies[Index].push_back(Earlier);
			for (const auto& Wait : Payload->CompletionWaits)
			{
				auto* Producer = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(Wait).Queue);
				if (!Producer || !Producer->GetCompletionTracker().Owns(Wait))
					throw std::runtime_error("Vulkan batch dependency has foreign completion authority.");
				const auto State = Wait.GetState();
				if (State == ERHIGPUSubmissionState::Submitted || State == ERHIGPUSubmissionState::Complete) continue;
				if (State != ERHIGPUSubmissionState::Pending)
					throw std::runtime_error("Vulkan batch dependency cannot complete successfully.");
				const auto It = std::ranges::find_if(Payloads, [&](const auto& Candidate) {
					return Candidate && FRHIGPUSyncPointBackend::GetPoint(Candidate->SyncPoint) == FRHIGPUSyncPointBackend::GetPoint(Wait);
				});
				if (It == Payloads.end())
					throw std::runtime_error("Vulkan batch is missing an unsubmitted producer.");
				Dependencies[Index].push_back(static_cast<size_t>(It - Payloads.begin()));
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
		// Topological edges alone cannot detect a reservation owned outside this batch.
		// Validate every queue's complete pending prefix before the first native call.
		for (const auto& QueueInfo : Device.GetQueueCapabilities().Queues)
		{
			std::vector<FRHIGPUSyncPointRef> SyncPoints;
			for (size_t Index : Order)
				if (FRHIGPUSyncPointBackend::GetPoint(Payloads[Index]->SyncPoint).Queue == QueueInfo.Id)
					SyncPoints.push_back(Payloads[Index]->SyncPoint);
			if (!SyncPoints.empty() && !Device.FindQueue(QueueInfo.Id)->GetCompletionTracker().CanSubmitBatch(SyncPoints))
				throw std::runtime_error("Vulkan batch is missing an earlier queue reservation.");
		}
		return Order;
	}

	auto FVulkanSubmissionCoordinator::TrySubmitPendingAllocation(
		const std::weak_ptr<void>& Owner, const FRHIGPUSyncPointRef& LatestUse) -> bool
	{
		CheckRHIExecutionThread();
		const auto Retained = Owner.lock();
		if (!Retained || LatestUse.GetState() != ERHIGPUSubmissionState::Pending) return false;
		std::vector<FVulkanPayload*> Selected;
		for (const auto& Payload : PendingPayloads)
			if (Payload->AllocationOwners.contains(Retained))
				Selected.push_back(Payload.get());
		// A lease reused by the current recording must not be submitted mid-draw.
		if (std::ranges::none_of(Selected, [&](const auto* Payload) {
			return FRHIGPUSyncPointBackend::GetPoint(Payload->SyncPoint) == FRHIGPUSyncPointBackend::GetPoint(LatestUse);
		})) return false;
		for (size_t Index = 0; Index < Selected.size(); ++Index)
		{
			const auto* Payload = Selected[Index];
			for (const auto& Candidate : PendingPayloads)
			{
				const auto Point = FRHIGPUSyncPointBackend::GetPoint(Candidate->SyncPoint);
				const bool bEarlier = &Candidate->Queue == &Payload->Queue
					&& Point.Value < FRHIGPUSyncPointBackend::GetPoint(Payload->SyncPoint).Value;
				const bool bProducer = std::ranges::any_of(Payload->CompletionWaits, [&](const auto& Wait) {
					return FRHIGPUSyncPointBackend::GetPoint(Wait) == Point;
				});
				if ((bEarlier || bProducer) && std::ranges::find(Selected, Candidate.get()) == Selected.end())
					Selected.push_back(Candidate.get());
			}
		}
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
		auto Payload = Context.Finalize();
		const auto SyncPoint = Payload->GetSyncPoint();
		PendingPayloads.push_back(std::move(Payload));
		return SyncPoint;
	}

	auto FVulkanSubmissionCoordinator::EnqueueTranslation(FVulkanPlatformCommandBatch& Batch) -> void
	{
		CheckRHIExecutionThread();
		for (auto& Payload : Batch.Payloads) PendingPayloads.push_back(std::move(Payload));
	}

	auto FVulkanSubmissionCoordinator::DiscardPending() -> void
	{
		CheckRHIExecutionThread();
		PendingPayloads.clear();
	}

	auto FVulkanSubmissionCoordinator::SubmitPendingContexts(FVulkanCommandListContext* CallingContext) -> void
	{
		SubmitFinalizedBatch(FinalizePendingContexts(CallingContext));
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
