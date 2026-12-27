#include "MetalSubmission.h"
#include "MetalBuffer.h"
#include "Backend/RHICreation.h"
#include "RHIThread.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	FMetalSubmissionState::FMetalSubmissionState(NS::SharedPtr<MTL::CommandQueue> InQueue)
		: SharedBuffers(std::make_shared<FMetalSharedBuffers>(InQueue->device(), Diagnostics))
		, UploadPool(*SharedBuffers)
		, ReadbackPool(*SharedBuffers)
		, Timeline(std::make_unique<FRHIGPUQueueTimeline>(FRHIQueueId{0}))
		, Queue(std::move(InQueue))
	{}

	auto FMetalSubmissionState::CreateCommandBuffer(const std::shared_ptr<void>& ReplayOwner) const -> NS::SharedPtr<MTL::CommandBuffer>
	{
		// Metal can release retained handles after the completion handler returns.
		// Only replay has an independent owner for every encoded RHI resource.
		auto Command = NS::RetainPtr(ReplayOwner ? Queue->commandBufferWithUnretainedReferences() : Queue->commandBuffer());
		if (!Command) RHITerminateOnFailure("Metal command queue", "command buffer allocation failed");
		return Command;
	}

	void FMetalSubmissionOwners::RetainReplay(const std::shared_ptr<void>& Owner)
	{
		// Serial translation can reattach the same lease across slices of one recording.
		for (const auto& Held : ReplayOwners.View())
			if (!Held.owner_before(Owner) && !Owner.owner_before(Held)) return;
		ReplayOwners.Push(Owner);
	}

	void FMetalSubmissionOwners::Retire(FMetalUploadPool& UploadPool, MTL::CommandBufferStatus Status, MTL::CommandBuffer* Completed)
	{
		for (auto& Readback : Readbacks)
		{
			FByteBuffer Bytes;
			if (Readback.Staging.Resolve(Status, Bytes))
				Readback.Request->Complete(std::move(Bytes));
			else
				Readback.Request->Fail();
		}
		for (const auto& Sample : TimingSamples)
		{
			Sample.Query->Complete(Status == MTL::CommandBufferStatusCompleted,
				Sample.bWholeBuffer ? Completed : nullptr);
		}
		if (Status == MTL::CommandBufferStatusCompleted) UploadPool.Recycle(Uploads);
		// Metal can keep a copy of the handler beyond timeline publication.
		*this = {};
	}

	void FMetalSubmissionOwners::Abandon()
	{
		for (const auto& Readback : Readbacks) Readback.Request->Abandon();
		for (const auto& Sample : TimingSamples) Sample.Query->Complete(false);
	}

	FMetalPendingSubmission::~FMetalPendingSubmission()
	{
		if (!Command) return;
		const FMetalAutoreleasePool Pool;
		Abandon();
	}

	auto FMetalPendingSubmission::GetOwners() -> FMetalSubmissionOwners&
	{
		if (!Owners) Owners = std::make_shared<FMetalSubmissionOwners>();
		return *Owners;
	}

	void FMetalPendingSubmission::Abandon()
	{
		Command.reset();
		if (!Owners) return;
		Owners->Abandon();
		Owners.reset();
	}

	void FMetalPlatformCommandBatch::Append(FMetalPendingSubmission&& Submission, const FRHIGPUSyncPointRef& Signal)
	{
		{
			std::lock_guard Lock(State->Mutex);
			requiref(State->Timeline->RegisterSyncPoint(Signal), "Metal GPU signal must be live and unassigned.");
		}
		Submission.Producer = Signal;
		Submissions.push_back(std::move(Submission));
	}

	FMetalPlatformCommandBatch::~FMetalPlatformCommandBatch()
	{
		// Submit consumes the entire batch. Only uncommitted recordings remain.
		if (Submissions.empty()) return;
		const FMetalAutoreleasePool Pool;
		for (auto& Submission : Submissions) Submission.Abandon();
		std::lock_guard Lock(State->Mutex);
		for (const auto& Submission : Submissions)
			if (Submission.Producer.GetState() == ERHIGPUSubmissionState::Pending)
				State->Timeline->Cancel(Submission.Producer);
	}

	void FMetalPendingSubmission::Track(const std::shared_ptr<FMetalSubmissionState>& State)
	{
		auto& Stats = *State->Diagnostics;
		auto& Payload = GetOwners();
		++State->PendingCallbacks;
		if (Stats.bEnabled)
		{
			std::lock_guard Lock(Stats.Mutex);
			if (Producer) Stats.Completion.LastSubmittedToken = FRHIGPUSyncPointBackend::GetPoint(Producer).Value;
			Stats.Memory.RetirementHighWater = std::max<uint64>(Stats.Memory.RetirementHighWater, State->PendingCallbacks);
			Payload.CommitTime = FMetalDiagnostics::FClock::now();
		}
		Command->addCompletedHandler(MTL::HandlerFunction(
			[State, Signal = Producer, Resources = std::move(Owners)](MTL::CommandBuffer* Completed) {
				State->Complete(Signal, *Resources, Completed->status(), Completed);
			}));
	}

	void FMetalPendingSubmission::CommitStandalone(const std::shared_ptr<FMetalSubmissionState>& State)
	{
		// A blocking read owns its lease on the stack and needs no callback without diagnostics.
		if (Owners || State->Diagnostics->bEnabled)
		{
			std::lock_guard Lock(State->Mutex);
			Track(State);
		}
		Commit();
	}

	void FMetalPendingSubmission::Commit()
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Metal.CommandBuffer.Commit");
		Command->commit();
	}

	void FMetalSubmissionState::WaitForIdle()
	{
		std::unique_lock Lock(Mutex);
		if (!PendingCallbacks) return;
		const FMetalDiagnostics::FWait Wait(*Diagnostics);
		Completion.wait(Lock, [this] { return PendingCallbacks == 0; });
	}

	void FMetalSubmissionState::Submit(FBatches Batches)
	{
		CheckRHIExecutionThread();
		DURIN_PROFILE_CPU_ZONE_NAMED("Metal.SubmitCommands");
		require(Batches.size() == 1);
		const FMetalAutoreleasePool Pool;
		auto& Sealed = static_cast<FMetalPlatformCommandBatch&>(*Batches.front());
		require(Sealed.State.get() == this);
		std::vector<FRHIGPUSyncPointRef> Signals;
		Signals.reserve(Sealed.Submissions.size());
		for (const auto& Submission : Sealed.Submissions)
			Signals.push_back(Submission.Producer);
		{
			std::lock_guard Lock(Mutex);
			for (const auto& Signal : Signals)
				require(Timeline->AssignTimelineValue(Signal));
			requiref(Timeline->CanSubmitBatch(Signals),
				"Metal queue submissions must form an ordered pending prefix.");
			for (auto& Submission : Sealed.Submissions)
			{
				const auto& Producer = Submission.Producer;
				Submission.Track(Sealed.State);
				Submission.Commit();
				requiref(Timeline->MarkSubmitted(Producer),
					"Metal queue lost an accepted GPU reservation.");
			}
		}
		Sealed.Submissions.clear();
	}

	void FMetalSubmissionState::Complete(const FRHIGPUSyncPointRef& Producer, FMetalSubmissionOwners& Owners,
		MTL::CommandBufferStatus Status, MTL::CommandBuffer* Completed)
	{
		const FMetalAutoreleasePool Pool;
		// Drop replay references before publishing completion or allowing shutdown to return.
		const auto CommitTime = Owners.CommitTime;
		Owners.Retire(UploadPool, Status, Completed);
		std::lock_guard Lock(Mutex);
		if (Producer)
		{
			if (Status == MTL::CommandBufferStatusCompleted)
				Timeline->ObserveCompleted(Producer);
			else
				Timeline->Fail();
		}
		auto& Stats = *Diagnostics;
		if (Stats.bEnabled)
		{
			std::lock_guard StatsLock(Stats.Mutex);
			auto& Counters = Stats.Completion;
			if (Status == MTL::CommandBufferStatusCompleted) ++Counters.CompletedCommandBuffers;
			else ++Counters.FailedCommandBuffers;
			if (CommitTime != FMetalDiagnostics::FClock::time_point{})
			{
				const auto Latency = FMetalDiagnostics::Elapsed(CommitTime);
				Counters.CompletionLatencyNanoseconds += Latency;
				Counters.MaxCompletionLatencyNanoseconds = std::max(Counters.MaxCompletionLatencyNanoseconds, Latency);
			}
			++Stats.Memory.RetirementReleasedCount;
		}
		--PendingCallbacks;
		Completion.notify_all();
	}
}
