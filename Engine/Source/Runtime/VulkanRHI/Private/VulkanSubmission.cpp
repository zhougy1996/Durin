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

	void FVulkanSubmissionCoordinator::Submit(FBatches Batches)
	{
		CheckRHIExecutionThread();
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
		for (auto& Batch : Batches)
		{
			auto& Native = static_cast<FVulkanPlatformCommandBatch&>(*Batch);
			const auto Valid = Native.RecordedAccess.ValidateOwnership(Native.Family);
			requiref(Valid, "{}", Valid.error());
			Native.RecordedAccess.CommitOwnership(Native.Family);
			if (Payloads.empty()) Payloads = std::move(Native.Payloads);
			else Payloads.append_range(std::views::as_rvalue(Native.Payloads));
		}
		SubmitOrdered(Payloads);
	}

	// Simulate queue admission before moving any payload or assigning a timeline
	// value. A position is a FIFO prefix length, never a native semaphore value.
	class FVulkanSubmissionCoordinator::FSchedule
	{
		struct FPosition
		{
			size_t Queue;
			size_t Prefix;
		};

		struct FFifo
		{
			FVulkanQueue* Queue;
			std::vector<size_t> Indices;
			size_t Required = 0;
			size_t Scheduled = 0;
			size_t NextWait = 0;
		};

	public:
		explicit FSchedule(FVulkanDevice& InDevice) : Device(InDevice) {}

		auto Build(std::span<const std::unique_ptr<FVulkanPayload>> Payloads,
			const FRHIGPUSyncPointRef& Target) -> std::vector<size_t>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.BuildOrder");
			Queues.reserve(Device.GetPhysicalQueues().size());
			Producers.reserve(Payloads.size());
			for (size_t Index = 0; Index < Payloads.size(); ++Index)
			{
				require(Payloads[Index]);
				IndexProducer(*Payloads[Index], Index);
			}
			if (Target)
			{
				const auto It = Producers.find(Target.GetReference());
				if (It == Producers.end()) return {};
				Request(It->second);
			}
			else
			{
				for (auto& Fifo : Queues) Fifo.Required = Fifo.Indices.size();
				Required = Payloads.size();
			}

			// Visit physical queues in first appearance order. Drain each ready
			// prefix, then revisit blocked heads after their producers advance.
			std::vector<size_t> Order;
			Order.reserve(Required);
			while (Order.size() < Required)
			{
				const auto Before = Order.size();
				const auto Requested = Required;
				for (auto& Fifo : Queues)
				{
					while (Fifo.Scheduled < Fifo.Required)
					{
						const auto Index = Fifo.Indices[Fifo.Scheduled];
						if (!Ready(Fifo, *Payloads[Index])) break;
						Order.push_back(Index);
						++Fifo.Scheduled;
						Fifo.NextWait = 0;
					}
				}
				if (Order.size() == Before && Required == Requested)
					throw std::runtime_error("Vulkan submission batch contains a dependency cycle.");
			}
			// Preserve fork launch order on ties. Moving an independent raster
			// reader into the first graphics submit can starve a compute reader
			// even though the two have no dependency.
			if (!Target && bReplayOrdered && Queues.size() > 1)
			{
				auto StartsCall = [&](size_t Previous, size_t Next) {
					auto& Queue = Payloads[Previous]->Queue;
					return &Queue != &Payloads[Next]->Queue || !Queue.GetTimelineSemaphore();
				};
				size_t ReplayCalls = 1, PlannedCalls = 1;
				for (size_t I = 1; I < Order.size(); ++I)
				{
					ReplayCalls += StartsCall(I - 1, I);
					PlannedCalls += StartsCall(Order[I - 1], Order[I]);
				}
				if (ReplayCalls <= PlannedCalls)
					for (size_t I = 0; I < Order.size(); ++I) Order[I] = I;
			}
			return Order;
		}

	private:
		void IndexProducer(const FVulkanPayload& Payload, size_t Index)
		{
			require(Device.FindQueue(Payload.Queue.GetId()) == &Payload.Queue);
			const auto& Signal = Payload.SyncPoint;
			if (!Payload.Queue.Owns(Signal) || Signal.GetState() != ERHIGPUSubmissionState::Pending
				|| FRHIGPUSyncPointBackend::GetPoint(Signal).Value != 0)
				throw std::runtime_error("Vulkan submission requires unassigned queue producers.");

			auto It = std::ranges::find(Queues, &Payload.Queue, &FFifo::Queue);
			if (It == Queues.end())
			{
				Queues.push_back({&Payload.Queue, {}});
				It = Queues.end() - 1;
			}
			It->Indices.push_back(Index);
			const FPosition Position{static_cast<size_t>(It - Queues.begin()), It->Indices.size()};
			if (!Producers.emplace(Signal.GetReference(), Position).second)
				throw std::runtime_error("Vulkan submission requires distinct queue producers.");
			for (const auto& Alias : Payload.SyncPoints)
				require(Producers.emplace(Alias.GetReference(), Position).second);
		}

		// Pressure starts with just the target. A blocked head can extend
		// another queue's required prefix without inspecting its unrelated tail.
		void Request(FPosition Position)
		{
			auto& Limit = Queues[Position.Queue].Required;
			if (Position.Prefix <= Limit) return;
			Required += Position.Prefix - Limit;
			Limit = Position.Prefix;
		}

		auto Ready(FFifo& Fifo, const FVulkanPayload& Payload) -> bool
		{
			for (; Fifo.NextWait < Payload.CompletionWaits.size(); ++Fifo.NextWait)
			{
				const auto& Wait = Payload.CompletionWaits[Fifo.NextWait];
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
				const auto Position = It->second;
				const auto& Source = Queues[Position.Queue];
				if (Source.Indices[Position.Prefix - 1] >= Fifo.Indices[Fifo.Scheduled])
					bReplayOrdered = false;
				if (Source.Scheduled < Position.Prefix)
				{
					Request(Position);
					return false;
				}
			}
			return true;
		}

		FVulkanDevice& Device;
		std::vector<FFifo> Queues;
		std::unordered_map<const FRHIGPUSyncPoint*, FPosition> Producers;
		size_t Required = 0;
		bool bReplayOrdered = true;
	};

	auto FVulkanSubmissionCoordinator::SubmitOrdered(std::vector<std::unique_ptr<FVulkanPayload>>& Payloads,
		const FRHIGPUSyncPointRef& Target) -> bool
	{
		auto* Observer = Device.GetSubmissionObserver();
		using FClock = IVulkanSubmissionObserver::FClock;
		const auto Begin = Observer ? FClock::now() : FClock::time_point{};
		std::vector<size_t> Order;
		try { Order = FSchedule(Device).Build(Payloads, Target); }
		catch (const std::runtime_error&)
		{
			if (Target) return false;
			throw;
		}
		if (Order.empty()) return false;
		std::vector<std::unique_ptr<FVulkanPayload>> Batch;
		Batch.reserve(Order.size());
		for (size_t Index : Order) Batch.push_back(std::move(Payloads[Index]));
		if (Target) std::erase_if(Payloads, [](const auto& Payload) { return !Payload; });
		if (Observer) Observer->OnSchedule(Batch.size(), Begin, FClock::now());
		SubmitNative(Batch);
		return true;
	}

	auto FVulkanSubmissionCoordinator::TrySubmitPending(const FRHIGPUSyncPointRef& Target) -> bool
	{
		CheckRHIExecutionThread();
		if (PendingPayloads.empty() || Target.GetState() != ERHIGPUSubmissionState::Pending) return false;
		return SubmitOrdered(PendingPayloads, Target);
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
		if (auto* Immediate = Device.GetImmediateContext()) Immediate->FlushValidationForSubmit();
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
