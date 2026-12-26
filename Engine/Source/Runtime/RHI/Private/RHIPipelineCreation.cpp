#include "RHIPipelineCreation.h"
#include "Profiling/Profiling.h"
#include "Tasks/Task.h"
#include "Backend/RHICreation.h"
#include "PendingPipelineCompilations.h"
#include "Backend/RHIPipelineStateCacheBackend.h"

#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FRHIPipelineMetadataTracker::FRHIPipelineMetadataTracker()
		: Used(std::make_shared<std::atomic<uint64>>(0))
	{
	}
	auto FRHIPipelineMetadataTracker::Reserve(uint64 Bytes) -> std::shared_ptr<void>
	{
		Used->fetch_add(Bytes);
		// On control-block allocation failure, shared_ptr also invokes this deleter.
		return std::shared_ptr<void>(nullptr, [Counter = Used, Bytes](void*) { Counter->fetch_sub(Bytes); });
	}
	namespace
	{
		thread_local bool GInPipelineCreator = false;

		using FKey = std::variant<FGraphicsPipelineStateKey, FComputePipelineStateKey>;

		template<typename T>
		auto DescriptionBytes(const T& Initializer, std::string_view Name) -> uint64
		{
			uint64 Bytes = sizeof(T);
			const auto Add = [&](uint64 Count, uint64 Stride) {
				if (Count > (std::numeric_limits<uint64>::max() - Bytes) / Stride)
					RHITerminateOnOutOfMemory("RHI pipeline description size overflow");
				else Bytes += Count * Stride;
			};
			Add(Name.size(), 1);
			Add(Initializer.PipelineLayout.BindingLayouts.size(), sizeof(FBindingLayout));
			Add(Initializer.PipelineLayout.PushConstantRanges.size(), sizeof(FPushConstantRange));
			for (const auto& Layout : Initializer.PipelineLayout.BindingLayouts)
				Add(Layout.BindingLayouts.size(), sizeof(FBindingLayoutItem));
			return Bytes;
		}
	}

	struct FPipelineCompilation::FState
	{
		explicit FState(FKey InIdentity, std::shared_ptr<void> InMetadata)
			: Metadata(std::move(InMetadata)), Identity(std::move(InIdentity)) {}
		std::shared_ptr<void> Metadata;
		Tasks::FTask Publication;
		const FKey Identity;
		std::shared_ptr<std::atomic<ERHIPipelineState>> Outcome = std::make_shared<std::atomic<ERHIPipelineState>>(ERHIPipelineState::Pending);
		std::atomic<EPSOPrecachePriority> Priority = EPSOPrecachePriority::Medium;
		std::weak_ptr<FPendingPipelineCompilations::FReadyQueue> Ready;
		mutable std::mutex Mutex;
		std::variant<FGraphicsPipelineStateRHIRef, FComputePipelineStateRHIRef> Pipeline;
	};

	auto FRHIPipelineStateObservation::GetState() const -> ERHIPipelineState
	{
		require(Outcome);
		return Outcome->load(std::memory_order_acquire);
	}
	auto FPipelineCompilation::GetStateObservation() const -> FRHIPipelineStateObservation
	{ return State ? FRHIPipelineStateObservation(State->Outcome) : FRHIPipelineStateObservation{}; }
	auto FPipelineCompilation::GetState() const -> ERHIPipelineState
	{
		require(State);
		return State->Outcome->load(std::memory_order_acquire);
	}
	auto FPipelineCompilation::GetGraphicsPipeline() const -> FGraphicsPipelineStateRHIRef
	{
		require(State);
		std::lock_guard Lock(State->Mutex);
		const auto* Native = std::get_if<FGraphicsPipelineStateRHIRef>(&State->Pipeline);
		return Native ? *Native : FGraphicsPipelineStateRHIRef{};
	}
	auto FPipelineCompilation::GetComputePipeline() const -> FComputePipelineStateRHIRef
	{
		require(State);
		std::lock_guard Lock(State->Mutex);
		const auto* Native = std::get_if<FComputePipelineStateRHIRef>(&State->Pipeline);
		return Native ? *Native : FComputePipelineStateRHIRef{};
	}
	auto FPipelineCompilation::IsCompute() const -> bool
	{
		return State && std::holds_alternative<FComputePipelineStateKey>(State->Identity);
	}
	auto FPipelineCompilation::GetPipelineLayout() const -> std::shared_ptr<const FPipelineLayoutDesc>
	{
		if (!State) return {};
		return std::visit([](const auto& Key) { return Key.PipelineLayout; }, State->Identity);
	}
	auto FPipelineCompilation::GetPriority() const -> EPSOPrecachePriority
	{ return State ? State->Priority.load() : EPSOPrecachePriority::NotSet; }
	auto FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(const FPipelineState& Pipeline) -> Tasks::FTask
	{
		return Pipeline.Compilation->GetCompletionTask();
	}
	auto FPipelineCompilation::GetCompletionTask() const -> Tasks::FTask
	{
		if (!State) return {};
		std::lock_guard Lock(State->Mutex);
		if (GetState() != ERHIPipelineState::Pending) return {};
		if (!State->Publication.IsValid())
			State->Publication = Private::FTaskRuntimeAccess::CreateTaskEvent("RHI.PipelinePublication");
		return State->Publication;
	}

	auto FPipelineCompilation::Wait() const -> ERHIPipelineState
	{ return GetStateObservation().Wait(); }
	auto FRHIPipelineStateObservation::Wait() const -> ERHIPipelineState
	{
		if (GetState() == ERHIPipelineState::Pending && !GInPipelineCreator && !IsExecutingRHICommands()
			&& !(GRHIThread && IsInRHIThread()) && !IsInWorkerThread())
			Outcome->wait(ERHIPipelineState::Pending, std::memory_order_acquire);
		return GetState();
	}

	// Pending owns stable nodes from registration through terminal publication.
	// The scheduler borrows nodes only while queued or executing.
	struct FPendingPipelineCompilations::FJob
	{
		size_t Hash;
		std::shared_ptr<FPipelineCompilation::FState> Compilation;
		std::variant<std::unique_ptr<const FRHIGraphicsPipelineCreationInputs>,
			std::unique_ptr<const FRHIComputePipelineCreationInputs>> Inputs;
		uint64 Bytes = 0;
		std::shared_ptr<void> Metadata;
	};

	// Compilation handles can outlive the device. A boost can temporarily pin
	// the scheduling lock and buckets, never the backend or pending jobs.
	struct FPendingPipelineCompilations::FReadyQueue
	{
		std::mutex Mutex;
		std::array<std::deque<FJob*>, size_t(EPSOPrecachePriority::Num)> Buckets;

		void BoostLocked(const std::shared_ptr<FPipelineCompilation::FState>& Work, EPSOPrecachePriority Priority)
		{
			const auto Previous = Work->Priority.load();
			if (Previous >= Priority) return;
			Work->Priority = Priority;
			// A lookup in progress will enqueue at the new priority. Running
			// jobs have already left the queue and cannot be preempted.
			auto& From = Buckets[size_t(Previous)];
			const auto It = std::ranges::find(From, Work, &FJob::Compilation);
			if (It == From.end()) return;
			Buckets[size_t(Priority)].push_back(*It);
			From.erase(It);
		}

		auto PopLocked() -> FJob*
		{
			for (auto It = Buckets.rbegin(); It != Buckets.rend(); ++It)
			{
				if (It->empty()) continue;
				auto* Job = It->front();
				It->pop_front();
				return Job;
			}
			return nullptr;
		}
	};

	auto FPipelineCompilation::BoostPriority(EPSOPrecachePriority Priority) const -> void
	{
		if (!State || Priority >= EPSOPrecachePriority::Num || State->Priority >= Priority) return;
		if (auto Ready = State->Ready.lock())
		{
			std::lock_guard Lock(Ready->Mutex);
			Ready->BoostLocked(State, Priority);
		}
	}

	struct FPendingPipelineCompilations::FState
	{
		// Protected by the owner's mutex. No key lookup or completion storage here.
		struct FPipelineCompileQueue
		{
			struct FDrainLifetime
			{
				explicit FDrainLifetime(FState& InOwner) : Owner(InOwner) {}
				~FDrainLifetime() { if (!Finished) Owner.CancelQueued(); }
				FState& Owner;
				bool Finished = false;
			};

			auto Enqueue(FState& Owner, FJob& Job) -> void
			{
				Owner.Ready->Buckets[size_t(Job.Compilation->Priority.load())].push_back(&Job);
				if (Active) return;
				Active = true;
				auto Ticket = std::make_shared<FDrainLifetime>(Owner);
				// Chain callable retirement as well as execution for device shutdown.
				const std::span Dependencies(&LastDrain, LastDrain.IsValid() ? 1 : 0);
				LastDrain = Tasks::Launch("RHI.PipelineCreation", [this, Ticket] {
					Drain(Ticket->Owner);
					Ticket->Finished = true;
				}, Dependencies);
			}

			auto Drain(FState& Owner) noexcept -> void
			{
				GInPipelineCreator = true;
				struct FCreatorScope { ~FCreatorScope() { GInPipelineCreator = false; } } Scope;
				while (true)
				{
					FJob* Job;
					{
						std::lock_guard Lock(Owner.Mutex);
						Job = Owner.Closed ? nullptr : Owner.Ready->PopLocked();
						if (!Job) { Active = false; return; }
						++Owner.Statistics.NativeRequests;
					}
					Owner.Execute(*Job);
				}
			}

			Tasks::TTask<void> LastDrain;
			bool Active = false;
		};

		explicit FState(FRHIPipelineCompileBackend InBackend) : Backend(std::move(InBackend)) {}

		auto Reserve(uint64 Bytes) -> std::shared_ptr<void>
		{ return Backend.ReserveMetadata ? Backend.ReserveMetadata(Bytes) : Metadata.Reserve(Bytes); }

		template<typename TKey>
		auto Admit(const TKey& ValidatedKey, EPSOPrecachePriority Priority) -> FAdmission
		{
			using THasher = std::conditional_t<std::same_as<TKey, FGraphicsPipelineStateKey>,
				FGraphicsPipelineStateKeyHasher, FComputePipelineStateKeyHasher>;
			const auto Hash = THasher{}(ValidatedKey);
			std::lock_guard Lock(Mutex);
			if (Closed) return {};
			FAdmission Result;
			const auto [Begin, End] = Pending.equal_range(Hash);
			for (auto It = Begin; It != End; ++It)
			{
				const auto& Existing = It->second.Compilation;
				const auto* Key = std::get_if<TKey>(&Existing->Identity);
				if (!Key || *Key != ValidatedKey) continue;
				++Statistics.SharedPendingHits;
				Result.Compilation.State = Existing;
				Ready->BoostLocked(Existing, Priority);
				return Result;
			}

			auto Shared = std::make_shared<FPipelineCompilation::FState>(
				ValidatedKey, Reserve(GetPipelineKeyOwnedBytes(ValidatedKey) + 256));
			Shared->Priority = Priority;
			Shared->Ready = Ready;
			Result.Compilation.State = Shared;
			auto It = Pending.emplace(Hash, FJob{Hash, std::move(Shared), {}, 0, {}});
			Result.NewJob = &It->second;
			++Lookups;
			++Statistics.UnfinishedRequests;
			return Result;
		}

		template<typename T>
		auto Start(FJob& Job, const T& Initializer, std::string_view Name,
			EGraphicsPipelinePurpose Purpose = EGraphicsPipelinePurpose::Runtime) -> void
		{
			// Admission already installed the unique job. Peers can subscribe even
			// if the backend completes inline or a lookup stalls during shutdown.
			constexpr bool Graphics = std::same_as<T, FGraphicsPipelineStateInitializer>;
			const auto& Key = Job.Compilation->Identity;
			auto Resident = [&] {
				if constexpr (Graphics) return Backend.FindGraphics(std::get<FGraphicsPipelineStateKey>(Key));
				else return Backend.FindCompute(std::get<FComputePipelineStateKey>(Key));
			}();
			if (!Resident && !Closed)
			{
				const auto Bytes = DescriptionBytes(Initializer, Name);
				Job.Metadata = Reserve(Bytes);
				if constexpr (Graphics) Job.Inputs = std::make_unique<const FRHIGraphicsPipelineCreationInputs>(Initializer, Name, Purpose);
				else Job.Inputs = std::make_unique<const FRHIComputePipelineCreationInputs>(Initializer, Name);
				std::lock_guard Lock(Mutex);
				if (!Closed)
				{
					Job.Bytes = Bytes + sizeof(FJob) + sizeof(FKey);
					Statistics.UnfinishedDescriptionBytes += Job.Bytes;
					Queue.Enqueue(*this, Job);
					EndLookup();
					return;
				}
			}
			Complete(Job, std::move(Resident));
			std::lock_guard Lock(Mutex);
			EndLookup();
		}

		auto EndLookup() -> void
		{
			if (--Lookups == 0 && Closed) Retired.notify_all();
		}

		auto Execute(FJob& Job) -> void
		{
			const auto& Key = Job.Compilation->Identity;
			if (const auto* Graphics = std::get_if<FGraphicsPipelineStateKey>(&Key))
				Complete(Job, Backend.CreateGraphics(*std::get<0>(Job.Inputs), *Graphics));
			else Complete(Job, Backend.CreateCompute(*std::get<1>(Job.Inputs), std::get<FComputePipelineStateKey>(Key)));
		}

		template<typename T>
		auto Complete(FJob& Job, T Native) -> void
		{
			Tasks::FTask Event;
			decltype(Pending)::node_type Retiring;
			{
				std::lock_guard Lock(Mutex);
				auto& Shared = *Job.Compilation;
				std::lock_guard StateLock(Shared.Mutex);
				const auto Outcome = Closed ? ERHIPipelineState::Canceled
					: Native != nullptr ? ERHIPipelineState::Ready : ERHIPipelineState::Failed;
				if constexpr (!std::same_as<T, std::nullptr_t>)
					if (Outcome == ERHIPipelineState::Ready) Shared.Pipeline = std::move(Native);
				Shared.Outcome->store(Outcome, std::memory_order_release);
				Event = std::move(Shared.Publication);
				--Statistics.UnfinishedRequests;
				Statistics.UnfinishedDescriptionBytes -= Job.Bytes;
				const auto [Begin, End] = Pending.equal_range(Job.Hash);
				auto It = std::find_if(Begin, End, [&](const auto& Pair) { return &Pair.second == &Job; });
				check(It != End);
				Retiring = Pending.extract(It);
			}
			// A continuation may immediately acquire another pipeline. Keep the
			// extracted node alive until notifications finish, outside both locks.
			Retiring.mapped().Compilation->Outcome->notify_all();
			if (Event.IsValid()) Private::FTaskRuntimeAccess::TriggerTaskEvent(Event);
		}

		auto CancelQueued() -> void
		{
			decltype(Ready->Buckets) Abandoned;
			{
				std::lock_guard Lock(Mutex);
				Closed = true;
				Abandoned.swap(Ready->Buckets);
			}
			for (auto& Bucket : Abandoned)
				for (auto* Job : Bucket) Complete(*Job, nullptr);
		}

		FRHIPipelineCompileBackend Backend;
		FRHIPipelineMetadataTracker Metadata;
		std::atomic<bool> Closed = false;
		const std::shared_ptr<FReadyQueue> Ready = std::make_shared<FReadyQueue>();
		std::mutex& Mutex = Ready->Mutex;
		std::unordered_multimap<size_t, FJob> Pending;
		size_t Lookups = 0;
		std::condition_variable Retired;
		FPipelineCompileQueue Queue;
		FRHIPipelineCreationStatistics Statistics;
		std::once_flag Join;
	};

	FPendingPipelineCompilations::FPendingPipelineCompilations(FRHIPipelineCompileBackend Backend)
		: State(std::make_unique<FState>(std::move(Backend))) {}
	FPendingPipelineCompilations::~FPendingPipelineCompilations() { Shutdown(); }
	auto FPendingPipelineCompilations::ReserveCacheMetadata(uint64 Bytes) -> std::shared_ptr<void>
	{ return State->Reserve(Bytes); }
	auto FPendingPipelineCompilations::IsClosed() const -> bool { return State->Closed.load(); }
	auto FPendingPipelineCompilations::CloseAdmission() -> void
	{
		std::lock_guard Lock(State->Mutex);
		State->Closed = true;
	}
	auto FPendingPipelineCompilations::Admit(const FGraphicsPipelineStateKey& Key, EPSOPrecachePriority Priority) -> FAdmission
	{ return State->Admit(Key, Priority); }
	auto FPendingPipelineCompilations::Admit(const FComputePipelineStateKey& Key, EPSOPrecachePriority Priority) -> FAdmission
	{ return State->Admit(Key, Priority); }
	auto FPendingPipelineCompilations::Start(FJob& Job, const FGraphicsPipelineStateInitializer& Initializer,
		std::string_view Name, EGraphicsPipelinePurpose Purpose) -> void
	{ State->Start(Job, Initializer, Name, Purpose); }
	auto FPendingPipelineCompilations::Start(FJob& Job, const FComputePipelineStateInitializer& Initializer, std::string_view Name) -> void
	{ State->Start(Job, Initializer, Name); }
	auto FPendingPipelineCompilations::GetStatistics() const -> FRHIPipelineCreationStatistics
	{
		std::lock_guard Lock(State->Mutex);
		return State->Statistics;
	}
	auto FPendingPipelineCompilations::Shutdown() -> void
	{
		std::call_once(State->Join, [this] {
			State->CancelQueued();
			if (State->Queue.LastDrain.IsValid())
			{
				const bool Joined = State->Queue.LastDrain.Wait(std::numeric_limits<double>::infinity());
				requiref(Joined, "Pipeline creation work could not join.");
			}
			std::unique_lock Lock(State->Mutex);
			State->Retired.wait(Lock, [&] { return State->Lookups == 0; });
			check(State->Pending.empty());
		});
	}
}
