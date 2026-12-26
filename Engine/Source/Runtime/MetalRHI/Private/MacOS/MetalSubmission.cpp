#include "MetalSubmission.h"

namespace Durin
{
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
			if (Status != MTL::CommandBufferStatusCompleted)
			{
				Readback.bReusable = false;
				Readback.Request->Fail();
				continue;
			}
			const auto* Bytes = static_cast<const std::byte*>(Readback.Buffer->contents());
			if (!Bytes) Readback.Request->Fail();
			else Readback.Request->Complete(FByteBuffer(Bytes, Bytes + Readback.ByteCount));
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
