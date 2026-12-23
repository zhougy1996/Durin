#include "VulkanSubmission.h"
#include "Backend/RHICompletionBackend.h"

#include "VulkanCommandBuffer.h"
#include "VulkanDevice.h"
#include "VulkanDescriptorSets.h"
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
		require(Queue.Owns(SyncPoint)
			&& SyncPoint.GetState() == ERHIGPUSubmissionState::Pending);
	}

	FVulkanPayload::~FVulkanPayload()
	{
		const auto State = SyncPoint.GetState();
		if (!TimingQueries.empty())
			Queue.GetDevice().GetGPUTimingManager().Discard(TimingQueries);
		if (State == ERHIGPUSubmissionState::Pending)
		{
			Queue.CancelUnsubmitted(SyncPoint);
			for (const auto& Point : SyncPoints) Queue.CancelUnsubmitted(Point);
			for (auto* CommandBuffer : CommandBuffers) CommandBuffer->Retire();
		}
		// Accepted payloads are destroyed by the consumer after native completion,
		// before publishing the queue value. Failed work stays quarantined.
		if (State != ERHIGPUSubmissionState::Failed && State != ERHIGPUSubmissionState::DeviceLost)
			for (auto* Container : DescriptorPoolSetContainers)
				Queue.GetDevice().GetDescriptorPoolsManager().ReleasePoolSet(*Container);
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
		const auto Order = BuildSubmissionOrder(Payloads);
		std::vector<std::unique_ptr<FVulkanPayload>> Ordered;
		Ordered.reserve(Order.size());
		for (size_t Index : Order) Ordered.push_back(std::move(Payloads[Index]));
		SubmitNative(Ordered);
	}

	auto FVulkanSubmissionCoordinator::BuildSubmissionOrder(
		std::span<const std::unique_ptr<FVulkanPayload>> Payloads, const FRHIGPUSyncPointRef& Target) -> std::vector<size_t>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.BuildOrder");
		// Build the entire dependency order before accepting any native work.
		// Enqueue order supplies FIFO edges. Logical signals may alias the same
		// producer and have no numeric timeline coordinate at this point.
		std::unordered_map<const FRHIGPUSyncPoint*, size_t> Producers;
		std::unordered_map<FVulkanQueue*, size_t> Tails;
		std::vector<std::vector<size_t>> Dependencies(Payloads.size());
		for (size_t Index = 0; Index < Payloads.size(); ++Index)
		{
			auto* Payload = Payloads[Index].get();
			require(Payload && Device.FindQueue(Payload->Queue.GetId()) == &Payload->Queue);
			const auto& Signal = Payload->SyncPoint;
			if (!Payload->Queue.Owns(Signal)
				|| Signal.GetState() != ERHIGPUSubmissionState::Pending
				|| FRHIGPUSyncPointBackend::GetPoint(Signal).Value != 0
				|| !Producers.emplace(Signal.GetReference(), Index).second)
				throw std::runtime_error("Vulkan submission requires distinct unassigned queue producers.");
			for (const auto& Point : Payload->SyncPoints)
				require(Producers.emplace(Point.GetReference(), Index).second);
			auto [It, First] = Tails.try_emplace(&Payload->Queue, Index);
			if (!First) Dependencies[Index].push_back(std::exchange(It->second, Index));
		}
		// For pressure, expand only the producer's dependency closure. Unrelated open
		// waits in a sealed suffix must not force that suffix into this submission.
		std::vector<size_t> Work;
		std::vector<bool> Pending(Payloads.size(), !Target);
		if (Target)
		{
			const auto It = Producers.find(Target.GetReference());
			if (It == Producers.end()) return {};
			Work.push_back(It->second);
			Pending[It->second] = true;
		}
		for (size_t Cursor = 0; Cursor < (Target ? Work.size() : Payloads.size()); ++Cursor)
		{
			const auto Index = Target ? Work[Cursor] : Cursor;
			const auto& Payload = Payloads[Index];
			for (const auto& Wait : Payload->CompletionWaits)
			{
				auto* Producer = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(Wait).Queue);
				if (!Producer || !Producer->Owns(Wait))
					throw std::runtime_error("Vulkan batch dependency has foreign completion authority.");
				const auto State = Wait.GetState();
				if (State == ERHIGPUSubmissionState::Submitted || State == ERHIGPUSubmissionState::Complete) continue;
				if (State != ERHIGPUSubmissionState::Pending)
					throw std::runtime_error("Vulkan batch dependency cannot complete successfully.");
				const auto It = Producers.find(Wait.GetReference());
				if (It == Producers.end())
					throw std::runtime_error("Vulkan batch is missing an unsubmitted producer.");
				Dependencies[Index].push_back(It->second);
			}
			if (Target)
				for (size_t Producer : Dependencies[Index])
					if (!Pending[Producer])
					{
						Pending[Producer] = true;
						Work.push_back(Producer);
					}
		}
		const size_t Count = Target ? Work.size() : Payloads.size();
		std::vector<size_t> Order;
		Order.reserve(Count);
		while (Order.size() != Count)
		{
			const auto Before = Order.size();
			for (size_t Index = 0; Index < Payloads.size(); ++Index)
				if (Pending[Index] && std::ranges::all_of(Dependencies[Index],
					[&](size_t Producer) { return !Pending[Producer]; }))
				{
					Pending[Index] = false;
					Order.push_back(Index);
				}
			if (Order.size() == Before)
				throw std::runtime_error("Vulkan submission batch contains a dependency cycle.");
		}
		return Order;
	}

	auto FVulkanSubmissionCoordinator::TrySubmitPending(const FRHIGPUSyncPointRef& Target) -> bool
	{
		CheckRHIExecutionThread();
		if (PendingPayloads.empty() || Target.GetState() != ERHIGPUSubmissionState::Pending) return false;
		std::vector<size_t> Order;
		try { Order = BuildSubmissionOrder(PendingPayloads, Target); }
		catch (const std::runtime_error&) { return false; }
		if (Order.empty()) return false;
		std::vector<std::unique_ptr<FVulkanPayload>> Batch;
		Batch.reserve(Order.size());
		for (size_t Index : Order) Batch.push_back(std::move(PendingPayloads[Index]));
		std::erase_if(PendingPayloads, [](const auto& Payload) { return !Payload; });
		SubmitNative(Batch);
		return true;
	}

	auto FVulkanSubmissionCoordinator::SubmitNative(std::span<std::unique_ptr<FVulkanPayload>> Ordered) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.SubmitNative");
		CheckRHIExecutionThread();
		bool Wake = false;
		try
		{
			while (!Ordered.empty())
			{
				auto& Queue = Ordered.front()->Queue;
				size_t Count = 1;
				if (Queue.GetTimelineSemaphore())
					while (Count < Ordered.size() && &Ordered[Count]->Queue == &Queue) ++Count;
				Wake |= Queue.SubmitPayloads(Ordered.first(Count));
				Ordered = Ordered.subspan(Count);
			}
		}
		catch (...)
		{
			if (Wake) Device.KickInterruptThread();
			throw;
		}
		if (Wake) Device.KickInterruptThread();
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
		if (auto* Immediate = Device.GetImmediateContext()) Immediate->FlushValidation(true);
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

	void FVulkanSubmissionCoordinator::WaitForUpload(const FRHIGPUSyncPointRef& Target)
	{
		CheckRHIExecutionThread();
		const auto Id = FRHIGPUSyncPointBackend::GetPoint(Target).Queue;
		auto* Queue = Device.FindQueue(Id);
		require(Queue && Queue->Owns(Target));
		if (Target.GetState() == ERHIGPUSubmissionState::Pending && !TrySubmitPending(Target))
			SubmitPendingContexts(Device.GetQueueContext(Id));
		// Synchronize with payload release even if the public signal already says Complete.
		require(Queue->WaitForSyncPoint(Target, UINT64_MAX) == ERHIGPUWaitResult::Complete);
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
