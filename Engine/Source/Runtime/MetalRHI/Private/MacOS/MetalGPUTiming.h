#pragma once

#include "CoreMinimal.h"
#include "MetalAutoreleasePool.h"
#include "RHIResources.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	// Shared pages amortize native sample-buffer allocations across live queries.
	struct FMetalGPUTimingPool
	{
		static constexpr uint32 Capacity = 256;
		static auto Create(MTL::Device& Device) -> std::shared_ptr<FMetalGPUTimingPool>;
		NS::SharedPtr<MTL::CounterSampleBuffer> Buffer;
		NS::SharedPtr<MTL::Buffer> Marker;
		std::mutex Mutex;
		std::array<bool, Capacity> Used{};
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
			: Pool(std::move(InPool)), Slot(InSlot) {}
		~FMetalGPUTimingQuery() override
		{
			std::lock_guard Lock(Pool->Mutex);
			Pool->Used[Slot] = false;
		}
		auto Invalidate() -> void { PublishInvalid(); }
		auto Resolve(uint64 FirstStart, uint64 LastEnd) -> void
		{
			const FMetalAutoreleasePool AutoreleasePool;
			if (GetResult().State != ERHIGPUTimingResultState::Pending) return;
			auto* Data = Pool->Buffer->resolveCounterRange(NS::Range::Make(Slot * 2, 2));
			if (!Data || Data->length() != sizeof(MTL::CounterResultTimestamp) * 2)
				return PublishInvalid();
			MTL::CounterResultTimestamp Samples[2];
			std::memcpy(Samples, Data->bytes(), sizeof(Samples));
			if (!Samples[0].timestamp || !Samples[1].timestamp
				|| Samples[0].timestamp == MTL::CounterErrorValue
				|| Samples[1].timestamp == MTL::CounterErrorValue
				|| Samples[1].timestamp < Samples[0].timestamp)
				return PublishInvalid();
			const uint64 Start = std::min<uint64>(FirstStart, Samples[0].timestamp);
			const uint64 End = std::max<uint64>(LastEnd, Samples[1].timestamp);
			PublishReady(End - Start);
		}
		std::shared_ptr<FMetalGPUTimingPool> Pool;
		uint32 Slot;
	};

	// A trailing blit can execute before earlier graphics work finishes. Include
	// the span of every fully enclosed command buffer without inserting a GPU wait.
	struct FMetalTimingInterval
	{
		explicit FMetalTimingInterval(FMetalGPUTimingQuery* InQuery) : Query(InQuery) {}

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
