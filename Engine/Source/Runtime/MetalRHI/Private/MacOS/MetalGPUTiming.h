#pragma once

#include "CoreMinimal.h"
#include "MetalAutoreleasePool.h"
#include "MetalDiagnostics.h"
#include "RHIResources.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	// Shared pages amortize native sample-buffer allocations across live queries.
	struct FMetalGPUTimingPool
	{
		static constexpr uint32 Capacity = 256;
		static auto Create(MTL::Device& Device, const std::shared_ptr<FMetalDiagnostics>& Diagnostics) -> std::shared_ptr<FMetalGPUTimingPool>;
		NS::SharedPtr<MTL::CounterSampleBuffer> Buffer;
		NS::SharedPtr<MTL::Buffer> Marker;
		std::mutex Mutex;
		std::shared_ptr<FMetalDiagnostics> Diagnostics;
		std::array<bool, Capacity> Used{};
		std::array<bool, Capacity> PreviouslyAllocated{};
		std::shared_ptr<FMetalGPUTimingPool> Next;
		~FMetalGPUTimingPool()
		{
			const FMetalAutoreleasePool Pool;
			Buffer.reset();
			Marker.reset();
		}
	};

	class FMetalGPUTimingQuery final : public FRHIGPUTimingQuery
	{
	public:
		FMetalGPUTimingQuery(std::shared_ptr<FMetalGPUTimingPool> InPool, uint32 InSlot)
			: Pool(std::move(InPool)), Slot(InSlot)
		{
			auto& Stats = *Pool->Diagnostics;
			if (!Stats.bEnabled) return;
			std::lock_guard Lock(Stats.Mutex);
			if (Pool->PreviouslyAllocated[Slot]) ++Stats.Timing.ReuseCount;
			Pool->PreviouslyAllocated[Slot] = true;
			++Stats.Timing.LiveIntervals;
			Stats.Timing.IntervalHighWater = std::max(Stats.Timing.IntervalHighWater, Stats.Timing.LiveIntervals);
		}
		~FMetalGPUTimingQuery() override
		{
			std::lock_guard Lock(Pool->Mutex);
			Pool->Used[Slot] = false;
			auto& Stats = *Pool->Diagnostics;
			if (!Stats.bEnabled) return;
			std::lock_guard StatsLock(Stats.Mutex);
			--Stats.Timing.LiveIntervals;
			RemoveInterval(Stats.Timing);
		}
		void BeginInterval() { Track(ERHIGPUTimingResultState::Pending); }
		void Invalidate()
		{
			Track(ERHIGPUTimingResultState::Invalid);
			PublishInvalid();
		}
		auto Resolve(uint64 FirstStart, uint64 LastEnd) -> void
		{
			const FMetalAutoreleasePool AutoreleasePool;
			if (GetResult().State != ERHIGPUTimingResultState::Pending) return;
			auto* Data = Pool->Buffer->resolveCounterRange(NS::Range::Make(Slot * 2, 2));
			if (!Data || Data->length() != sizeof(MTL::CounterResultTimestamp) * 2)
				return Invalidate();
			MTL::CounterResultTimestamp Samples[2];
			std::memcpy(Samples, Data->bytes(), sizeof(Samples));
			if (!Samples[0].timestamp || !Samples[1].timestamp
				|| Samples[0].timestamp == MTL::CounterErrorValue
				|| Samples[1].timestamp == MTL::CounterErrorValue
				|| Samples[1].timestamp < Samples[0].timestamp)
				return Invalidate();
			const uint64 Start = std::min<uint64>(FirstStart, Samples[0].timestamp);
			const uint64 End = std::max<uint64>(LastEnd, Samples[1].timestamp);
			Track(ERHIGPUTimingResultState::Ready);
			PublishReady(End - Start);
		}
		std::shared_ptr<FMetalGPUTimingPool> Pool;
		uint32 Slot;

	private:
		ERHIGPUTimingResultState Tracked = ERHIGPUTimingResultState::Invalid;
		void RemoveInterval(FRHIGPUTimingStatistics& Timing)
		{
			if (Tracked == ERHIGPUTimingResultState::Pending) --Timing.PendingIntervals;
			if (Tracked == ERHIGPUTimingResultState::Ready) --Timing.ReadyIntervals;
		}
		void Track(ERHIGPUTimingResultState State)
		{
			auto& Stats = *Pool->Diagnostics;
			if (!Stats.bEnabled) return;
			std::lock_guard Lock(Stats.Mutex);
			RemoveInterval(Stats.Timing);
			Tracked = State;
			if (State == ERHIGPUTimingResultState::Pending) ++Stats.Timing.PendingIntervals;
			else if (State == ERHIGPUTimingResultState::Ready) ++Stats.Timing.ReadyIntervals;
			else ++Stats.Timing.InvalidResultCount;
		}
	};

	// A trailing blit can execute before earlier graphics work finishes. Include
	// the span of every fully enclosed command buffer without inserting a GPU wait.
	struct FMetalTimingInterval
	{
		explicit FMetalTimingInterval(FMetalGPUTimingQuery* InQuery) : Query(InQuery) { Query->BeginInterval(); }

		auto AddSubmission() -> void
		{
			std::lock_guard Lock(Mutex);
			++Pending;
		}

		auto Complete(bool bSuccess, MTL::CommandBuffer* WholeBuffer = nullptr) -> void
		{
			std::lock_guard Lock(Mutex);
			bFailed |= !bSuccess;
			if (bSuccess && WholeBuffer)
			{
				const double Start = WholeBuffer->GPUStartTime();
				const double End = WholeBuffer->GPUEndTime();
				if (Start > 0 && End >= Start && End < double(std::numeric_limits<int64>::max()) / 1.e9)
				{
					FirstStart = std::min(FirstStart, uint64(std::llround(Start * 1.e9)));
					LastEnd = std::max(LastEnd, uint64(std::llround(End * 1.e9)));
				}
			}
			if (--Pending != 0) return;
			if (bFailed) Query->Invalidate();
			else Query->Resolve(FirstStart, LastEnd);
		}

		TRefCountPtr<FMetalGPUTimingQuery> Query;
	private:
		// Reserve the end marker up front so an early completion cannot publish.
		uint32 Pending = 1;
		std::mutex Mutex;
		uint64 FirstStart = std::numeric_limits<uint64>::max();
		uint64 LastEnd = 0;
		bool bFailed = false;
	};
}
