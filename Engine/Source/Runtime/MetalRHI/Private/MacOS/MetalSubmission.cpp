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
		, Timeline(std::make_unique<FRHIGPUQueueTimeline>(FRHIQueueId{0}))
		, ReadbackPool(std::make_shared<FMetalReadbackPool>(SharedBuffers))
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

	void FMetalSubmissionOwners::Release()
	{
		const FMetalAutoreleasePool Pool;
		Drawable.reset();
		Readbacks.clear();
		TimingSamples.clear();
		Uploads.clear();
		Uniforms.clear();
		StorageOwners.clear();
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
			Sample.Interval->Complete(Status == MTL::CommandBufferStatusCompleted,
				Sample.bWholeBuffer ? Completed : nullptr);
		}
		if (Status == MTL::CommandBufferStatusCompleted) UploadPool.Recycle(Uploads);
		Release();
	}

	void FMetalSubmissionOwners::Abandon()
	{
		for (const auto& Readback : Readbacks) Readback.Request->Abandon();
		for (const auto& Sample : TimingSamples) Sample.Interval->Complete(false);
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
		for (const auto& Submission : Submissions) Submission.Owners->Abandon();
		if (Submissions.empty()) return;
		std::lock_guard Lock(State->Mutex);
		for (const auto& Submission : Submissions)
			if (Submission.Producer.GetState() == ERHIGPUSubmissionState::Pending)
				State->Timeline->Cancel(Submission.Producer);
	}

	static void TrackMetalSubmission(const std::shared_ptr<FMetalSubmissionState>& State,
		MTL::CommandBuffer& Command, const FRHIGPUSyncPointRef& Producer,
		const std::shared_ptr<FMetalSubmissionOwners>& Owners)
	{
		Command.addCompletedHandler(MTL::HandlerFunction(
			[State, Producer, Owners](MTL::CommandBuffer* Completed) {
				CompleteMetalSubmission(*State, Producer, *Owners, Completed->status(), Completed);
			}));
		++State->PendingCallbacks;
		auto& Stats = *State->Diagnostics;
		if (!Stats.bEnabled) return;
		std::lock_guard Lock(Stats.Mutex);
		if (Producer) Stats.Completion.LastSubmittedToken = FRHIGPUSyncPointBackend::GetPoint(Producer).Value;
		Stats.Memory.RetirementHighWater = std::max<uint64>(Stats.Memory.RetirementHighWater, State->PendingCallbacks);
		Owners->CommitTime = FMetalDiagnostics::FClock::now();
	}

	void CommitStandaloneMetalCommand(const std::shared_ptr<FMetalSubmissionState>& State, MTL::CommandBuffer& Command,
		const std::shared_ptr<FMetalSubmissionOwners>& Owners)
	{
		if (Owners)
		{
			std::lock_guard Lock(State->Mutex);
			TrackMetalSubmission(State, Command, {}, Owners);
		}
		Command.commit();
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
				TrackMetalSubmission(Sealed.State, *Submission.Command.get(), Producer, Submission.Owners);
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Metal.CommandBuffer.Commit");
					Submission.Command->commit();
				}
				requiref(Timeline->MarkSubmitted(Producer),
					"Metal queue lost an accepted GPU reservation.");
			}
		}
		Sealed.Submissions.clear();
	}

	auto CompleteMetalSubmission(FMetalSubmissionState& State,
		const FRHIGPUSyncPointRef& Producer, FMetalSubmissionOwners& Owners,
		MTL::CommandBufferStatus Status, MTL::CommandBuffer* Completed) -> void
	{
		const FMetalAutoreleasePool Pool;
		// Drop replay references before publishing completion or allowing shutdown to return.
		Owners.Retire(State.UploadPool, Status, Completed);
		std::lock_guard Lock(State.Mutex);
		if (Producer)
		{
			if (Status == MTL::CommandBufferStatusCompleted)
				State.Timeline->ObserveCompleted(Producer);
			else
				State.Timeline->Fail();
		}
		auto& Stats = *State.Diagnostics;
		if (Stats.bEnabled)
		{
			std::lock_guard StatsLock(Stats.Mutex);
			auto& Completion = Stats.Completion;
			if (Status == MTL::CommandBufferStatusCompleted) ++Completion.CompletedCommandBuffers;
			else ++Completion.FailedCommandBuffers;
			if (Owners.CommitTime != FMetalDiagnostics::FClock::time_point{})
			{
				const auto Latency = FMetalDiagnostics::Elapsed(Owners.CommitTime);
				Completion.CompletionLatencyNanoseconds += Latency;
				Completion.MaxCompletionLatencyNanoseconds = std::max(Completion.MaxCompletionLatencyNanoseconds, Latency);
			}
			++Stats.Memory.RetirementReleasedCount;
		}
		--State.PendingCallbacks;
		State.Completion.notify_all();
	}
}
