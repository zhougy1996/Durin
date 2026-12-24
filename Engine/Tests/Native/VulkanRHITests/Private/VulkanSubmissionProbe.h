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
	struct FSubmissionSample
	{
		uint64 Calls = 0, Payloads = 0, Waits = 0, Covered = 0;
		uint64 Schedules = 0, ScheduledPayloads = 0, ScheduleNs = 0;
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
			Invalid = false;
			WaitBeforeLastSubmit = false;
			SawHostWait = false;
		}

		auto Snapshot() const -> FSubmissionSample
		{
			EXPECT_FALSE(Invalid) << "Unexpected submit layout or probe capacity exceeded";
			EXPECT_FALSE(WaitBeforeLastSubmit) << "Host wait before submission completed";
			EXPECT_GT(Sample.Calls, 0u);
			if (Device.UseMinimalSubmits()) EXPECT_EQ(Sample.Covered, 0u);
			return Sample;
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

		void OnSchedule(size_t PayloadCount, FClock::time_point Begin, FClock::time_point End) noexcept override
		{
			++Sample.Schedules;
			Sample.ScheduledPayloads += PayloadCount;
			Sample.ScheduleNs += Ns(End - Begin);
		}

		void OnSubmit(FRHIQueueId Queue, uint64 FirstValue, std::span<const vk::SubmitInfo> Infos,
			FClock::time_point Begin, FClock::time_point End) noexcept override
		{
			if (Sample.Calls++) Sample.BetweenNs += Ns(Begin - LastEnd);
			LastEnd = End;
			const auto Elapsed = Ns(End - Begin);
			Sample.SubmitNs += Elapsed;
			if (Sample.Calls == 1) Sample.FirstNs = Elapsed;
			else if (Queue == Device.GetGraphicsQueue()->GetId()) Sample.ReturnNs += Elapsed;
			else Sample.ComputeNs += Elapsed;
			WaitBeforeLastSubmit |= SawHostWait;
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
			SawHostWait = true;
			switch (Kind)
			{
			case EWait::DeviceIdle: Sample.IdleNs += Ns(End - Begin); break;
			case EWait::Publication: Sample.PublicationNs += Ns(End - Begin); break;
			case EWait::Native: Sample.NativeWaitNs += Ns(End - Begin); break;
			}
		}

		FVulkanDevice& Device;
		FSubmissionSample Sample;
		std::array<FPayload, 32> Payloads{};
		FClock::time_point LastEnd;
		bool Invalid = false, WaitBeforeLastSubmit = false, SawHostWait = false;
	};
}
