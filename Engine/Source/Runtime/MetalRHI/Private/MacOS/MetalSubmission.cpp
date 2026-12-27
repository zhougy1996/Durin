#include "MetalSubmission.h"
#include "MetalBuffer.h"

namespace Durin
{
	FMetalSubmissionState::FMetalSubmissionState(NS::SharedPtr<MTL::CommandQueue> InQueue)
		: SharedBuffers(std::make_shared<FMetalSharedBuffers>(InQueue->device(), Diagnostics))
		, Queue(std::move(InQueue))
		, Timeline(std::make_unique<FRHIGPUQueueTimeline>(FRHIQueueId{0}))
		, ReadbackPool(std::make_shared<FMetalReadbackPool>(SharedBuffers))
	{}

	void TrackMetalSubmission(const std::shared_ptr<FMetalSubmissionState>& State,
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

	auto CompleteMetalSubmission(FMetalSubmissionState& State,
		const FRHIGPUSyncPointRef& Producer, FMetalSubmissionOwners& Owners,
		MTL::CommandBufferStatus Status, MTL::CommandBuffer* Completed) -> void
	{
		const FMetalAutoreleasePool Pool;
		for (auto& Readback : Owners.Readbacks)
		{
			FByteBuffer Bytes;
			if (Status == MTL::CommandBufferStatusCompleted && Readback.Staging.CopyTo(Bytes))
				Readback.Request->Complete(std::move(Bytes));
			else
			{
				Readback.Staging.Discard();
				Readback.Request->Fail();
			}
		}
		for (const auto& Sample : Owners.TimingSamples)
		{
			Sample.Interval->Complete(Status == MTL::CommandBufferStatusCompleted,
				Sample.bWholeBuffer ? Completed : nullptr);
		}
		// Release GPU dependencies before publishing completion/allowing shutdown to return.
		Owners.Release();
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
