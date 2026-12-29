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
		// RHI reserves a query for one recording until the last contribution retires.
		void BeginInterval()
		{
			std::lock_guard Lock(Mutex);
			require(Pending == 0);
			Pending = 1; // The open scope transfers this reservation to its end marker.
			FirstStart = std::numeric_limits<uint64>::max();
			LastEnd = 0;
			bFailed = false;
		}

		auto AddSubmission() -> void
		{
			std::lock_guard Lock(Mutex);
			require(Pending);
			++Pending;
		}

		auto Complete(bool bSuccess, MTL::CommandBuffer* WholeBuffer = nullptr) -> void
		{
			std::lock_guard Lock(Mutex);
			require(Pending);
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
			if (bFailed) PublishInvalid();
			else Resolve();
		}

		std::shared_ptr<FMetalGPUTimingPool> Pool;
		uint32 Slot;

	private:
		std::mutex Mutex;
		uint32 Pending = 0;
		uint64 FirstStart = 0;
		uint64 LastEnd = 0;
		bool bFailed = false;

		auto Resolve() -> void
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
	};

	// Only fully enclosed command buffers may extend the marker span.
	struct FMetalTimingSample
	{
		TRefCountPtr<FMetalGPUTimingQuery> Query;
		bool bWholeBuffer;
	};
}
