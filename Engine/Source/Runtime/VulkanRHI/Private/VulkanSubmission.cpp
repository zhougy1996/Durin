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
			std::deque<size_t> Indices;
			size_t Consumed = 0;
			// Borrowed from the first unresolved wait on the current head.
			const FRHIGPUSyncPoint* BlockedOn = nullptr;
			size_t ReportedDepth = 0;
			size_t Required = 0;
			size_t Scheduled = 0;
			size_t NextWait = 0;
		};

	public:
		explicit FSchedule(FVulkanDevice& InDevice) : Device(InDevice) {}

		// Slots are owned by the caller so failed work always returns to the
		// RHI thread. Only deferred replay can retain work across calls.
		auto Plan(FBatch& Payloads, const FRHIGPUSyncPointRef& Target = {}, FBatch* Retained = nullptr) -> FBatch
		{
			auto* Observer = Device.GetSubmissionObserver();
			using FClock = IVulkanSubmissionObserver::FClock;
			const auto Begin = Observer ? FClock::now() : FClock::time_point{};
			auto& Slots = Retained ? *Retained : Payloads;
			if (Queues.empty())
			{
				if (Retained) Slots = std::move(Payloads);
				IndexBatch(Slots);
			}
			else AppendBatch(Slots, Payloads);

			const auto Order = Build(Slots, Target);
			if (Retained && Order.size() < Required)
			{
				for (auto& Fifo : Queues)
				{
					const auto Depth = Fifo.Indices.size() - Fifo.Scheduled;
					if (Depth && Depth != Fifo.ReportedDepth)
					{
						ReportStall(Fifo, Fifo.ReportedDepth ? EStall::Grow : EStall::Park, Depth);
					}
				}
			}
			if (Order.empty() || (!Target && !Retained && Order.size() != Required)) return {};
			const bool Partial = Order.size() < Required;
			if (Partial) ConsumePrefixes(Slots, Order);

			// Allocate before transferring ownership. The worker must never
			// destroy a pending payload during exception unwinding.
			FBatch Batch;
			if (Order.size() == Slots.size() && std::ranges::is_sorted(Order)) Batch = std::move(Slots);
			else
			{
				Batch.reserve(Order.size());
				for (size_t Index : Order) Batch.push_back(std::move(Slots[Index]));
				if (Target) std::erase_if(Slots, [](const auto& Payload) { return !Payload; });
				else if (!Partial) Slots.clear();
			}
			if (!Partial) Reset();
			if (Observer) Observer->OnSchedule(Order.size(), Begin, FClock::now());
			return Batch;
		}

		void Reset()
		{
			for (auto& Fifo : Queues)
				if (Fifo.ReportedDepth) ReportStall(Fifo, EStall::Abandon, 0);
			Queues.clear();
			Producers.clear();
			FreeSlots.clear();
			Required = 0;
			bReplayOrdered = true;
		}

	private:
		void IndexBatch(const FBatch& Slots)
		{
			Queues.reserve(Device.GetPhysicalQueues().size());
			Producers.reserve(Slots.size());
			for (size_t Index = 0; Index < Slots.size(); ++Index)
			{
				require(Slots[Index]);
				IndexProducer(*Slots[Index], Index);
			}
		}

		void AppendBatch(FBatch& Slots, FBatch& Payloads)
		{
			// A slot is stable while parked. Recycle dispatched positions
			// so an independent queue can run indefinitely behind a gap.
			for (auto& Payload : Payloads)
			{
				require(Payload);
				size_t Index = Slots.size();
				if (FreeSlots.empty()) Slots.push_back(std::move(Payload));
				else
				{
					Index = FreeSlots.back();
					FreeSlots.pop_back();
					Slots[Index] = std::move(Payload);
				}
				IndexProducer(*Slots[Index], Index);
			}
		}

		void ConsumePrefixes(const FBatch& Slots, std::span<const size_t> Order)
		{
			FreeSlots.reserve(FreeSlots.size() + Order.size());
			for (auto& Fifo : Queues)
			{
				Fifo.Consumed += Fifo.Scheduled;
				for (size_t I = 0; I < Fifo.Scheduled; ++I) Fifo.Indices.pop_front();
				Fifo.Scheduled = 0;
			}
			for (auto Index : Order)
			{
				Producers.erase(Slots[Index]->SyncPoint.GetReference());
				for (const auto& Alias : Slots[Index]->SyncPoints) Producers.erase(Alias.GetReference());
				FreeSlots.push_back(Index);
			}
		}

		auto Build(const FBatch& Payloads, const FRHIGPUSyncPointRef& Target) -> std::vector<size_t>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.BuildOrder");
			if (Target)
			{
				const auto It = Producers.find(Target.GetReference());
				if (It == Producers.end()) return {};
				Request(It->second);
			}
			else
			{
				for (auto& Fifo : Queues) Fifo.Required = Fifo.Indices.size();
				Required = Payloads.size() - FreeSlots.size();
			}

			// Visit physical queues in first appearance order. Drain each ready
			// prefix, then revisit blocked heads after their producers advance.
			std::vector<size_t> Order;
			if (bReplayOrdered) Order.reserve(Required);
			while (Order.size() < Required)
			{
				const auto Before = Order.size();
				const auto Requested = Required;
				for (auto& Fifo : Queues)
				{
					while (!Fifo.BlockedOn && Fifo.Scheduled < Fifo.Required)
					{
						const auto Index = Fifo.Indices[Fifo.Scheduled];
						const auto& Payload = *Payloads[Index];
						if (!Ready(Fifo, Payload)) break;
						// Wake on simulated issue, not just producer arrival.
						Wake(Payload.SyncPoint);
						for (const auto& Alias : Payload.SyncPoints) Wake(Alias);
						Order.push_back(Index);
						++Fifo.Scheduled;
						Fifo.NextWait = 0;
					}
				}
				if (Order.size() == Before && Required == Requested)
				{
					CheckBlockedHeads();
					bReplayOrdered = false;
					if (Target) return {};
					break;
				}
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

		using EStall = IVulkanSubmissionObserver::EStall;

		void ReportStall(FFifo& Fifo, EStall Event, size_t Depth)
		{
			Fifo.ReportedDepth = Depth;
			const auto Id = Fifo.Queue->GetId();
			DURIN_RENDER_TRACE(RHISubmission, RenderTracing::NativeQueueDepth(Id.Index, Depth, Event == EStall::Abandon));
			if (auto* Observer = Device.GetSubmissionObserver())
				Observer->OnQueueStall(Id, Event, Depth, IVulkanSubmissionObserver::FClock::now());
		}

		void Wake(const FRHIGPUSyncPointRef& Signal)
		{
			for (auto& Fifo : Queues)
			{
				if (Fifo.BlockedOn != Signal.GetReference()) continue;
				if (Fifo.ReportedDepth) ReportStall(Fifo, EStall::Wake, 0);
				Fifo.BlockedOn = nullptr;
			}
		}

		// Each stalled queue has one outgoing edge. A chain must end at
		// an external producer within at most one visit per physical queue.
		void CheckBlockedHeads() const
		{
			for (const auto& Start : Queues)
			{
				const auto* Head = &Start;
				for (size_t Depth = 0; Head->BlockedOn; ++Depth)
				{
					if (Depth >= Queues.size())
						throw std::runtime_error("Vulkan submission batch contains a dependency cycle.");
					const auto It = Producers.find(Head->BlockedOn);
					if (It == Producers.end()) break;
					Head = &Queues[It->second.Queue];
				}
			}
		}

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
			const FPosition Position{static_cast<size_t>(It - Queues.begin()), It->Consumed + It->Indices.size()};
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
				{
					Fifo.BlockedOn = Wait.GetReference();
					return false;
				}
				auto Position = It->second;
				const auto& Source = Queues[Position.Queue];
				Position.Prefix -= Source.Consumed;
				if (Source.Indices[Position.Prefix - 1] >= Fifo.Indices[Fifo.Scheduled])
					bReplayOrdered = false;
				if (Source.Scheduled < Position.Prefix)
				{
					Fifo.BlockedOn = Wait.GetReference();
					Request(Position);
					return false;
				}
			}
			return true;
		}

		FVulkanDevice& Device;
		std::vector<FFifo> Queues;
		std::vector<size_t> FreeSlots;
		std::unordered_map<const FRHIGPUSyncPoint*, FPosition> Producers;
		size_t Required = 0;
		bool bReplayOrdered = true;
	};

	// The RHI owner is the only writer to the inbox. Native preparation,
	// driver calls and cancellation all run outside its lock.
	class FVulkanSubmissionCoordinator::FSubmissionThread final : public FRunnable
	{
		using FClock = IVulkanSubmissionObserver::FClock;
		using FTicket = std::shared_ptr<FRHISubmissionAcceptance>;
		struct FRequest
		{
			FBatch Payloads;
			EDispatch Mode;
			FClock::time_point Enqueued;
			FTicket After;
		};
		// The producer fills one block while the worker consumes the other.
		// Detaching a prefix of the stream only swaps two pointers.
		struct FRequestBlock
		{
			static constexpr size_t Capacity = 8;
			std::array<FRequest, Capacity> Requests{};
			FTicket Before;
			size_t Count = 0;
			bool Empty() const { return !Count && !Before; }
			bool Full() const { return Count == Capacity; }
		};

	public:
		explicit FSubmissionThread(FVulkanSubmissionCoordinator& InOwner) : Owner(InOwner), Schedule(InOwner.Device) {}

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
				require(!Busy && Inbox->Empty() && !Failure);
				Stopping = true;
			}
			Work.notify_one();
			Worker->WaitForCompletion();
		}

		void Dispatch(FBatch&& Batch, EDispatch Mode)
		{
			std::unique_lock Lock(Mutex);
			auto* Observer = Owner.Device.GetSubmissionObserver();
			const bool Full = Inbox->Full();
			const auto Begin = Full && Observer ? FClock::now() : FClock::time_point{};
			if (Full)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.Backpressure");
				Progress.wait(Lock, [&] { return !Inbox->Full() || Failure; });
			}
			if (Failure) Rethrow(Lock);
			const auto Enqueued = Observer ? FClock::now() : FClock::time_point{};
			const bool Wake = Inbox->Empty();
			Inbox->Requests[Inbox->Count++] = {std::move(Batch), Mode, Enqueued, {}};
			Lock.unlock();
			if (Wake) Work.notify_one();
			if (Full && Observer) Observer->OnWait(IVulkanSubmissionObserver::EWait::Backpressure, Begin, Enqueued);
		}

		auto Seal() -> FTicket
		{
			std::unique_lock Lock(Mutex);
			if (Failure) Rethrow(Lock);
			if (!Busy && Inbox->Empty()) return {};
			// If the worker already owns the tail, put the boundary before
			// the next take. Never mutate a detached request or use a slot.
			auto& Slot = Inbox->Count ? Inbox->Requests[Inbox->Count - 1].After : Inbox->Before;
			require(!Slot);
			auto Ticket = std::make_shared<FRHISubmissionAcceptance>();
			Slot = Ticket;
			Lock.unlock();
			Work.notify_one();
			return Ticket;
		}

		void Drain()
		{
			std::unique_lock Lock(Mutex);
			if (Failure) Rethrow(Lock);
			if (!Busy && Inbox->Empty()) return;
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.WaitForAcceptance");
			auto* Observer = Owner.Device.GetSubmissionObserver();
			const auto Begin = Observer ? FClock::now() : FClock::time_point{};
			// No future producer may be required to complete this boundary.
			Closing = true;
			Work.notify_one();
			Progress.wait(Lock, [&] { return Failure || (!Busy && Inbox->Empty()); });
			Closing = false;
			if (Failure) Rethrow(Lock);
			Lock.unlock();
			if (Observer) Observer->OnWait(IVulkanSubmissionObserver::EWait::Acceptance, Begin, FClock::now());
		}

	private:
		[[noreturn]] void Rethrow(std::unique_lock<std::mutex>& Lock)
		{
			// The worker has stopped consuming. Return the entire unaccepted
			// suffix to the RHI owner before opening admission again.
			auto Rejected = std::move(Blocks);
			Inbox->Count = Local->Count = 0;
			auto Unsubmitted = std::move(Active);
			auto Parked = std::move(Retained);
			auto Error = std::exchange(Failure, {});
			Lock.unlock();
			std::rethrow_exception(Error);
		}

		void Accept(FTicket& Ticket)
		{
			if (!Ticket) return;
			if (!Retained.empty())
				throw std::runtime_error("Vulkan submission closed with a missing producer.");
			std::exchange(Ticket, {})->Resolve();
		}

		// Failure stops admission. Remove every pending marker before the
		// RHI owner can reclaim either block. Trigger outside the inbox lock.
		void RejectTickets(std::unique_lock<std::mutex>& Lock)
		{
			std::array<FTicket, 2 * (FRequestBlock::Capacity + 1)> Pending;
			size_t Count = 0;
			for (auto* Block : {Local, Inbox})
			{
				if (Block->Before) Pending[Count++] = std::move(Block->Before);
				for (auto& Request : std::span(Block->Requests).first(Block->Count))
					if (Request.After) Pending[Count++] = std::move(Request.After);
			}
			const auto Error = Failure;
			Lock.unlock();
			for (size_t I = 0; I < Count; ++I) Pending[I]->Resolve(Error);
			Lock.lock();
		}

		void Consume(IVulkanSubmissionObserver* Observer, FClock::time_point Taken)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.ConsumeInbox");
			Accept(Local->Before);
			if (Observer && Local->Count) Observer->OnInboxTake(Local->Count, Taken);
			for (auto& Request : std::span(Local->Requests).first(Local->Count))
			{
				if (Observer) Observer->OnRequestStart(Request.Enqueued, FClock::now());
				Process(Request);
				Accept(Request.After);
				// Appending to a parked FIFO can leave a vector of empty slots.
				Request.Payloads = FBatch{};
			}
			Local->Count = 0;
		}

		void Process(FRequest& Current)
		{
			if (Current.Mode == EDispatch::Preordered)
			{
				require(Retained.empty());
				Active = std::move(Current.Payloads);
			}
			else
			{
				const bool Extend = Current.Mode == EDispatch::Deferred || !Retained.empty();
				Active = Schedule.Plan(Current.Payloads, {}, Extend ? &Retained : nullptr);
				if (Active.empty())
				{
					if (!Extend) throw std::runtime_error("Vulkan batch is missing an unsubmitted producer.");
					return;
				}
			}
			Owner.SubmitNative(Active);
			Active.clear();
		}

		uint32 Run() override
		{
			SubmissionDevice = &Owner.Device;
			std::unique_lock Lock(Mutex);
			for (;;)
			{
				// A parked dependency still counts as busy. Keep taking requests
				// so the inbox limit cannot prevent its producer from arriving.
				Work.wait(Lock, [&] { return Stopping || (!Failure && (!Inbox->Empty() || (Closing && Busy))); });
				if (Stopping) break;
				Busy = true;
				const bool ClosedWithGap = Inbox->Empty();
				auto* Observer = Owner.Device.GetSubmissionObserver();
				const auto Taken = Observer ? FClock::now() : FClock::time_point{};
				if (!ClosedWithGap)
				{
					require(Local->Empty());
					std::swap(Inbox, Local);
					// Only a full inbox could have a producer waiting for space.
					if (Local->Full()) Progress.notify_one();
				}
				Lock.unlock();
				std::exception_ptr Error;
				try
				{
					if (ClosedWithGap)
						throw std::runtime_error("Vulkan submission closed with a missing producer.");
					Consume(Observer, Taken);
				}
				catch (...)
				{
					Schedule.Reset();
					Error = std::current_exception();
				}
				Lock.lock();
				Failure = std::move(Error);
				Busy = !Failure && !Retained.empty();
				if (Failure || (!Busy && Inbox->Empty() && Closing)) Progress.notify_one();
				if (Failure) RejectTickets(Lock);
			}
			SubmissionDevice = nullptr;
			return 0;
		}

		FVulkanSubmissionCoordinator& Owner;
		std::unique_ptr<FRunnableThread> Worker;
		std::mutex Mutex;
		std::condition_variable Work, Progress;
		// Fixed storage keeps admission and failure handoff allocation-free.
		std::array<FRequestBlock, 2> Blocks{};
		FRequestBlock* Inbox = &Blocks[0];
		FRequestBlock* Local = &Blocks[1];
		// All payload owners survive exceptions and are reclaimed on the RHI thread.
		FBatch Active, Retained;
		FSchedule Schedule;
		std::exception_ptr Failure;
		bool Busy = false, Closing = false, Stopping = false;
	};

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
		auto Queues = Device.GetPhysicalQueues();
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
		EndOfPipeTask = Tasks::Launch("Vulkan.EndOfPipe",
			[Signals = std::move(Signals), Task = std::move(Task)]() mutable {
				Task(!Signals.empty() && std::ranges::all_of(Signals, &FRHIGPUSyncPointRef::IsComplete));
			}, Prerequisites);
		if (Markers.empty()) return;
		if (Thread) Thread->Dispatch(std::move(Markers), EDispatch::Preordered);
		else SubmitNative(Markers);
	}

	void FVulkanSubmissionCoordinator::WaitForEndOfPipe() const
	{
		if (EndOfPipeTask.IsValid()) require(EndOfPipeTask.Wait());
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

	auto FVulkanSubmissionCoordinator::SealSubmissions() -> std::shared_ptr<FRHISubmissionAcceptance>
	{
		CheckRHIExecutionThread();
		return Thread ? Thread->Seal() : nullptr;
	}

	void FVulkanSubmissionCoordinator::DrainSubmissions()
	{
		CheckRHIExecutionThread();
		if (Thread) Thread->Drain();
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
		Dispatch(std::move(Payloads), EDispatch::Deferred);
	}

	void FVulkanSubmissionCoordinator::Dispatch(FBatch&& Batch, EDispatch Mode)
	{
		CheckRHIExecutionThread();
		if (Batch.empty()) return;
		if (Thread)
		{
			// A direct caller cannot supply a later producer. Give the worker
			// the effective boundary so it also preflights this as a closed batch.
			if (Mode == EDispatch::Deferred && !RHIRegisterSubmissionDrain(*this))
				Mode = EDispatch::Immediate;
			Thread->Dispatch(std::move(Batch), Mode);
			if (Mode != EDispatch::Deferred) DrainSubmissions();
			return;
		}
		if (Mode != EDispatch::Preordered)
		{
			auto Ordered = FSchedule(Device).Plan(Batch);
			if (Ordered.empty()) throw std::runtime_error("Vulkan batch is missing an unsubmitted producer.");
			Batch = std::move(Ordered);
		}
		SubmitNative(Batch);
	}

	auto FVulkanSubmissionCoordinator::TrySubmitPending(const FRHIGPUSyncPointRef& Target) -> bool
	{
		// Only pressure may extract a subset of RHI-owned recordings.
		DrainSubmissions();
		if (PendingPayloads.empty() || Target.GetState() != ERHIGPUSubmissionState::Pending) return false;
		FBatch Batch;
		try { Batch = FSchedule(Device).Plan(PendingPayloads, Target); }
		catch (const std::runtime_error&) { return false; }
		if (Batch.empty()) return false;
		Dispatch(std::move(Batch), EDispatch::Preordered);
		return true;
	}

	auto FVulkanSubmissionCoordinator::SubmitNative(std::span<std::unique_ptr<FVulkanPayload>> Ordered) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Submission.SubmitNative");
		check(IsSubmissionThread(Device) || IsInRHIExecutionThread());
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

	auto FVulkanSubmissionCoordinator::SubmitPendingContexts(FVulkanCommandListContext* CallingContext,
		EAcceptance Acceptance) -> void
	{
		CheckRHIExecutionThread();
		if (Acceptance == EAcceptance::BeforeReturn) DrainSubmissions();
		if (auto* Immediate = Device.GetImmediateContext()) Immediate->FlushValidationForSubmit();
		if (auto Batch = FinalizePendingContexts(CallingContext))
			Dispatch(std::move(Batch->Payloads),
				Acceptance == EAcceptance::ReplayBoundary ? EDispatch::Deferred : EDispatch::Immediate);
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
		const auto Id = FRHIGPUSyncPointBackend::GetPoint(Target).Queue;
		auto* Queue = Device.FindQueue(Id);
		require(Queue && Queue->Owns(Target));
		// TrySubmitPending drains first. Acceptance may have resolved the target.
		if (!TrySubmitPending(Target) && Target.GetState() == ERHIGPUSubmissionState::Pending)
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
