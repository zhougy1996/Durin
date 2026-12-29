#include "GPUProfiler.h"

#include "Containers/InlineAllocator.h"

namespace Durin
{
	static auto TickDelta(uint64 Begin, uint64 End, uint32 Bits) -> uint64
	{
		const auto Mask = std::numeric_limits<uint64>::max() >> (64 - Bits);
		return (End - Begin) & Mask;
	}

	static auto ToNanoseconds(uint64 Ticks, double Period) -> uint64
	{
		const auto Nanoseconds = std::round(static_cast<long double>(Ticks) * Period);
		constexpr auto Max = std::numeric_limits<uint64>::max();
		return Nanoseconds >= static_cast<long double>(Max) ? Max : static_cast<uint64>(Nanoseconds);
	}

	FRHIGPUTimingQuery::FRHIGPUTimingQuery()
		: FRHIResource(ERHIResourceType::GPUTimingQuery)
	{
	}

	auto FRHIGPUTimingQuery::ReadResult() const -> FRHIGPUTimingResult
	{
		if (State == EState::Ready) return {ERHIGPUTimingResultState::Ready, Duration};
		if (State == EState::Invalid) return {ERHIGPUTimingResultState::Invalid};
		return {ERHIGPUTimingResultState::Pending};
	}

	auto FRHIGPUTimingQuery::GetResult() const -> FRHIGPUTimingResult
	{
		std::lock_guard Lock(ResultMutex);
		return ReadResult();
	}

	auto FRHIGPUTimingQuery::TryReserveRecording() -> bool
	{
		std::lock_guard Lock(ResultMutex);
		if (State == EState::Recorded || State == EState::Committed) return false;
		State = EState::Recorded;
		return true;
	}

	auto FRHIGPUTimingQuery::CommitRecording() -> bool
	{
		std::lock_guard Lock(ResultMutex);
		if (State != EState::Recorded) return false;
		State = EState::Committed;
		return true;
	}

	auto FRHIGPUTimingQuery::CancelRecording() -> void
	{
		std::lock_guard Lock(ResultMutex);
		if (State == EState::Recorded) State = EState::Invalid;
	}

	auto FRHIGPUTimingQuery::PublishTimestamps(FRHIQueueId Queue, uint64 Begin, uint64 End,
		uint32 ValidBits, double NanosecondsPerTick, bool bSharedClock) -> void
	{
		if (!ValidBits || ValidBits > 64 || !std::isfinite(NanosecondsPerTick) || NanosecondsPerTick <= 0)
			return PublishInvalid();

		const uint64 Elapsed = ToNanoseconds(TickDelta(Begin, End, ValidBits), NanosecondsPerTick);
		std::lock_guard Lock(ResultMutex);
		Sample = {Queue, bSharedClock ? ValidBits : 0u, Begin, End, NanosecondsPerTick};
		Duration = Elapsed;
		State = EState::Ready;
	}

	auto FRHIGPUTimingQuery::PublishReady(uint64 DurationNanoseconds) -> void
	{
		std::lock_guard Lock(ResultMutex);
		Sample = {};
		Duration = DurationNanoseconds;
		State = EState::Ready;
	}

	auto FRHIGPUTimingQuery::PublishInvalid() -> void
	{
		std::lock_guard Lock(ResultMutex);
		State = EState::Invalid;
	}

	auto FRHIGPUProfiler::ResolveTimeline(std::span<const FGPUTimingQueryRHIRef> Queries,
		std::span<FRHIGPUInterval> Intervals) -> ERHIGPUTimingResultState
	{
		using EState = ERHIGPUTimingResultState;
		if (Queries.empty() || Queries.size() != Intervals.size()) return EState::Invalid;

		// Copy each completed sample under its own lock. Never hold two query locks.
		TInlineArray<FRHIGPUTimingQuery::FSample, 8> Samples;
		uint32 Bits = 64;
		for (const auto& Query : Queries)
		{
			if (!Query) return EState::Invalid;
			std::lock_guard Lock(Query->ResultMutex);
			const auto State = Query->ReadResult().State;
			if (State != EState::Ready) return State;
			if (!Query->Sample.ValidBits) return EState::Unsupported;
			Bits = std::min(Bits, Query->Sample.ValidBits);
			Samples.Push(Query->Sample);
		}

		// Truncate to the common counter width before subtracting the origin.
		const auto View = Samples.View();
		const auto Origin = View.front().Begin;
		const auto Period = View.front().NanosecondsPerTick;
		const uint64 HalfPeriod = uint64{1} << (Bits - 1);
		for (size_t Index = 0; Index < View.size(); ++Index)
		{
			const auto& Sample = View[Index];
			if (Sample.NanosecondsPerTick != Period) return EState::Invalid;
			const uint64 Begin = TickDelta(Origin, Sample.Begin, Bits);
			const uint64 End = TickDelta(Origin, Sample.End, Bits);
			if (Begin > End || End >= HalfPeriod) return EState::Invalid;
			const uint64 EndNs = ToNanoseconds(End, Period);
			if (EndNs == std::numeric_limits<uint64>::max()) return EState::Invalid;
			Intervals[Index] = {Sample.Queue, ToNanoseconds(Begin, Period), EndNs};
		}
		return EState::Ready;
	}
}
