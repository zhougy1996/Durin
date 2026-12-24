#pragma once

#include "Backend/RHICompletionBackend.h"
#include "RHICommandList.h"
#include "VulkanDevice.h"
#include "VulkanQueue.h"
#include "VulkanSubmission.h"

#include <cstdio>
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	struct FQueueStallSample
	{
		uint64 Parks = 0, Wakes = 0, Abandoned = 0, PeakDepth = 0;
		uint64 ParkedNs = 0, OtherQueueCalls = 0;
	};

	struct FSubmissionSample
	{
		uint64 Calls = 0, Payloads = 0, Waits = 0, Covered = 0;
		uint64 Schedules = 0, ScheduledPayloads = 0, ScheduleNs = 0;
		uint64 Requests = 0, PeakDepth = 0, InboxNs = 0, WorkerPlans = 0;
		uint64 Takes = 0, Detached = 0, LocalNs = 0;
		FQueueStallSample Graphics, Compute;
		uint64 BackpressureNs = 0, FullInbox = 0, CallsBeforeLastAdmission = 0;
		uint64 WorkerCalls = 0, LaunchNs = 0, AcceptanceNs = 0;
		uint64 FirstNs = 0, ComputeNs = 0, ReturnNs = 0;
		uint64 SubmitNs = 0, BetweenNs = 0, IdleNs = 0, PublicationNs = 0, NativeWaitNs = 0;
	};

	// One graphics and at most one compute queue. Use only across drained frames.
	// RHI callbacks never allocate. The rendering thread reads after FlushRHIThread.
	class FVulkanSubmissionProbe final : public IVulkanSubmissionObserver
	{
	public:
		explicit FVulkanSubmissionProbe(FVulkanDevice& InDevice) : Device(InDevice)
		{
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] { Device.SetSubmissionObserver(this); });
		}
		~FVulkanSubmissionProbe()
		{
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] { Device.SetSubmissionObserver(nullptr); });
		}
		FVulkanSubmissionProbe(const FVulkanSubmissionProbe&) = delete;
		auto operator=(const FVulkanSubmissionProbe&) -> FVulkanSubmissionProbe& = delete;

		void Reset()
		{
			Sample = {};
			ParkedAt = {};
			LastAdmission = {};
			PlanEnd = {};
			Invalid = false;
			WaitBeforeLastSubmit = false;
			SawHostWait = false;
		}

		// Read only after the executor fence. Keep the two host clocks aligned.
		auto FirstDriverOverlap(FClock::time_point Begin, FClock::time_point End) const -> uint64
		{
			if (!Sample.Calls) return 0;
			const auto Start = std::max(Begin, FirstDriverEntry);
			const auto Finish = std::min(End, Returns[0]);
			return Finish > Start ? Ns(Finish - Start) : 0;
		}

		auto Snapshot() const -> FSubmissionSample
		{
			EXPECT_FALSE(Invalid) << "Unexpected submit layout or probe capacity exceeded";
			EXPECT_FALSE(WaitBeforeLastSubmit) << "Host wait before submission completed";
			EXPECT_GT(Sample.Calls, 0u);
			EXPECT_EQ(Sample.WorkerCalls, Device.GetSubmissionCoordinator().UsesSubmissionThread() ? Sample.Calls : 0u);
			if (Device.UseMinimalSubmits()) EXPECT_EQ(Sample.Covered, 0u);
			EXPECT_EQ(Sample.Graphics.Parks, Sample.Graphics.Wakes + Sample.Graphics.Abandoned);
			EXPECT_EQ(Sample.Compute.Parks, Sample.Compute.Wakes + Sample.Compute.Abandoned);
			auto Result = Sample;
			for (size_t I = 0; I < std::min<size_t>(Sample.Calls, Returns.size()); ++I)
				Result.CallsBeforeLastAdmission += Returns[I] < LastAdmission;
			return Result;
		}

		void Inspect(const char* Policy, std::span<const FRHIGPUSyncPointRef> Signals,
			uint32 Compute, uint32 Raster, bool Async, bool Ordered, uint64 ComputeEnd, uint64 RasterEnd) const
		{
			ASSERT_FALSE(Invalid);
			for (size_t I = 0; I < Sample.Payloads; ++I)
			{
				const auto& P = Payloads[I];
				std::printf("[AsyncRDG.Submit] policy=%s call=%llu queue=%u token=%llu commands=%u wait_value=%llu stage=%x\n",
					Policy, static_cast<unsigned long long>(P.Call), P.Point.Queue.Index,
					static_cast<unsigned long long>(P.Point.Value), P.Commands,
					static_cast<unsigned long long>(P.WaitValue), P.Stage);
			}
			for (size_t I = 0; I < Signals.size(); ++I)
			{
				const auto Point = FRHIGPUSyncPointBackend::GetPoint(Signals[I]);
				const auto View = std::span(Payloads).first(Sample.Payloads);
				ASSERT_NE(std::ranges::find(View, Point, &FPayload::Point), View.end());
				std::printf("[AsyncRDG.Signal] policy=%s batch=%zu queue=%u token=%llu\n", Policy, I,
					Point.Queue.Index, static_cast<unsigned long long>(Point.Value));
			}
			if (!Async)
			{
				EXPECT_EQ(Sample.Waits, 0u);
				return;
			}
			const auto Point = [&](size_t I) { return FRHIGPUSyncPointBackend::GetPoint(Signals[I]); };
			// A resource release may precede the signal for the entire logical batch.
			const auto C = Point(Compute), G = Point(Raster);
			ASSERT_NE(C.Queue, G.Queue);
			ASSERT_GT(ComputeEnd, 0u);
			ASSERT_GT(RasterEnd, 0u);
			ASSERT_LE(ComputeEnd, C.Value);
			if (Device.BatchTransitions()) EXPECT_EQ(ComputeEnd, C.Value);
			ASSERT_LE(RasterEnd, G.Value);
			const auto View = std::span(Payloads).first(Sample.Payloads);
			const auto ComputeInfo = std::ranges::find(View, FRHIGPUCompletionPoint{C.Queue, ComputeEnd}, &FPayload::Point);
			const auto RasterInfo = std::ranges::find(View, FRHIGPUCompletionPoint{G.Queue, RasterEnd}, &FPayload::Point);
			ASSERT_NE(ComputeInfo, View.end());
			ASSERT_NE(RasterInfo, View.end());
			// Both orders take three calls. Preserve the compute launch before
			// raster while checking its actual wait separately below.
			EXPECT_EQ(RasterInfo->Call, 3u);
			EXPECT_EQ(ComputeInfo->Call, 2u);
			std::printf("[AsyncRDG.Readers] policy=%s compute_end=%llu raster_end=%llu\n", Policy,
				static_cast<unsigned long long>(ComputeEnd), static_cast<unsigned long long>(RasterEnd));
			// Queue FIFO covers waits in earlier submit infos, even in the same native call.
			auto Covers = [&](FRHIGPUCompletionPoint End, uint64 Value) {
				return std::ranges::any_of(std::span(Payloads).first(Sample.Payloads), [&](const auto& P) {
					return P.Point.Queue == End.Queue && P.Point.Value <= End.Value && P.WaitValue >= Value;
				});
			};
			EXPECT_TRUE(Covers({C.Queue, ComputeEnd}, Point(0).Value));
			EXPECT_EQ(Covers({G.Queue, RasterEnd}, ComputeEnd), Ordered);
			EXPECT_TRUE(Covers(Point(Signals.size() - 1), C.Value));
		}

	private:
		struct FPayload
		{
			FRHIGPUCompletionPoint Point;
			uint64 Call, WaitValue;
			uint32 Commands, Stage;
		};

		static auto Ns(FClock::duration Delta) noexcept -> uint64
		{
			return std::chrono::duration_cast<std::chrono::nanoseconds>(Delta).count();
		}

		void OnQueueStall(FRHIQueueId Queue, EStall Event, size_t Depth, FClock::time_point At) noexcept override
		{
			const bool Graphics = Queue == Device.GetGraphicsQueue()->GetId();
			auto& Stats = Graphics ? Sample.Graphics : Sample.Compute;
			auto& Start = ParkedAt[Graphics ? 0 : 1];
			Invalid |= (Event == EStall::Park) != (Start == FClock::time_point{});
			Stats.PeakDepth = std::max<uint64>(Stats.PeakDepth, Depth);
			switch (Event)
			{
			case EStall::Park:
				++Stats.Parks;
				Start = At;
				break;
			case EStall::Grow: break;
			case EStall::Wake:
			case EStall::Abandon:
				if (Event == EStall::Wake) ++Stats.Wakes;
				else ++Stats.Abandoned;
				Stats.ParkedNs += Ns(At - Start);
				Start = {};
				break;
			}
		}

		void OnInboxTake(size_t Count, FClock::time_point Taken) noexcept override
		{
			++Sample.Takes;
			Sample.Detached += Count;
			Sample.PeakDepth = std::max<uint64>(Sample.PeakDepth, Count);
			LastTake = Taken;
		}

		void OnRequestStart(FClock::time_point Enqueued, FClock::time_point Started) noexcept override
		{
			++Sample.Requests;
			LastAdmission = Enqueued;
			Invalid |= Enqueued > LastTake || LastTake > Started;
			Sample.InboxNs += Ns(Started - Enqueued);
			Sample.LocalNs += Ns(Started - LastTake);
		}

		void OnSchedule(size_t PayloadCount, FClock::time_point Begin, FClock::time_point End) noexcept override
		{
			++Sample.Schedules;
			if (FVulkanSubmissionCoordinator::IsSubmissionThread(Device)) ++Sample.WorkerPlans;
			Sample.ScheduledPayloads += PayloadCount;
			Sample.ScheduleNs += Ns(End - Begin);
			PlanEnd = End;
		}

		void OnSubmit(FRHIQueueId Queue, uint64 FirstValue, std::span<const vk::SubmitInfo> Infos,
			FClock::time_point Begin, FClock::time_point End) noexcept override
		{
			if (FVulkanSubmissionCoordinator::IsSubmissionThread(Device)) ++Sample.WorkerCalls;
			if (PlanEnd != FClock::time_point{})
			{
				Sample.LaunchNs += Ns(Begin - PlanEnd);
				PlanEnd = {};
			}
			if (!Sample.Calls) FirstDriverEntry = Begin;
			if (Sample.Calls < Returns.size()) Returns[Sample.Calls] = End;
			if (Queue == Device.GetGraphicsQueue()->GetId())
				Sample.Compute.OtherQueueCalls += ParkedAt[1] != FClock::time_point{};
			else Sample.Graphics.OtherQueueCalls += ParkedAt[0] != FClock::time_point{};
			if (Sample.Calls++) Sample.BetweenNs += Ns(Begin - LastEnd);
			LastEnd = End;
			const auto Elapsed = Ns(End - Begin);
			Sample.SubmitNs += Elapsed;
			if (Sample.Calls == 1) Sample.FirstNs = Elapsed;
			else if (Queue == Device.GetGraphicsQueue()->GetId()) Sample.ReturnNs += Elapsed;
			else Sample.ComputeNs += Elapsed;
			WaitBeforeLastSubmit |= SawHostWait.load();
			for (const auto& Info : Infos)
			{
				if (Sample.Payloads == Payloads.size())
				{
					Invalid = true;
					return;
				}
				auto& P = Payloads[Sample.Payloads++];
				P = {{Queue, FirstValue++}, Sample.Calls, 0, Info.commandBufferCount, 0};
				if (!Info.waitSemaphoreCount) continue;
				// The fixture is headless. Any wait must be the opposite queue's timeline.
				const auto* Other = Queue == Device.GetGraphicsQueue()->GetId()
					? Device.GetComputeQueue() : Device.GetGraphicsQueue();
				const auto* Timeline = static_cast<const vk::TimelineSemaphoreSubmitInfo*>(Info.pNext);
				if (!Other || Info.waitSemaphoreCount != 1 || Info.pWaitSemaphores[0] != Other->GetTimelineSemaphore()
					|| !Timeline || Timeline->sType != vk::StructureType::eTimelineSemaphoreSubmitInfo
					|| Timeline->waitSemaphoreValueCount != 1)
				{
					Invalid = true;
					continue;
				}
				P.WaitValue = Timeline->pWaitSemaphoreValues[0];
				P.Stage = static_cast<uint32>(Info.pWaitDstStageMask[0]);
				++Sample.Waits;
				// This is a numeric comparison, not permission to remove a memory dependency.
				if (std::ranges::any_of(std::span(Payloads).first(Sample.Payloads - 1), [&](const auto& Prior) {
					return Prior.Point.Queue == P.Point.Queue && Prior.Stage == P.Stage && Prior.WaitValue >= P.WaitValue;
				})) ++Sample.Covered;
			}
		}

		void OnWait(EWait Kind, FClock::time_point Begin, FClock::time_point End) noexcept override
		{
			if (Kind != EWait::Acceptance && Kind != EWait::Backpressure) SawHostWait = true;
			switch (Kind)
			{
			case EWait::Backpressure:
				++Sample.FullInbox;
				Sample.BackpressureNs += Ns(End - Begin);
				break;
			case EWait::Acceptance: Sample.AcceptanceNs += Ns(End - Begin); break;
			case EWait::DeviceIdle: Sample.IdleNs += Ns(End - Begin); break;
			case EWait::Publication: Sample.PublicationNs += Ns(End - Begin); break;
			case EWait::Native: Sample.NativeWaitNs += Ns(End - Begin); break;
			}
		}

		FVulkanDevice& Device;
		FSubmissionSample Sample;
		std::array<FPayload, 32> Payloads{};
		std::array<FClock::time_point, 32> Returns{};
		std::array<FClock::time_point, 2> ParkedAt{};
		FClock::time_point FirstDriverEntry{}, PlanEnd{}, LastEnd{}, LastAdmission{}, LastTake{};
		bool Invalid = false, WaitBeforeLastSubmit = false;
		std::atomic<bool> SawHostWait{false};
	};
}
