#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

namespace Durin
{
	class DWorld;
	class DObject;

	// Opaque slot index and process-wide serial number for one timer registration.
	struct FTimerHandle
	{
		// A valid handle may refer to a timer that has since expired.
		auto IsValid() const -> bool { return Value != 0; }
		auto Invalidate() -> void { Value = 0; }
		auto operator<=>(const FTimerHandle&) const = default;

	private:
		friend class FTimerManager;
		static constexpr uint32 IndexBits = 24;
		static constexpr uint32 MaxIndex = 1u << IndexBits;
		static constexpr uint64 MaxSerialNumber = 1ull << (64 - IndexBits);
		auto GetIndex() const -> uint32 { return static_cast<uint32>(Value) & (MaxIndex - 1); }
		uint64 Value = 0;
	};
	static_assert(sizeof(FTimerHandle) == sizeof(uint64));

	// Game-thread-only, non-retaining object bindings and World-scoped gameplay timers.
	class FTimerManager
	{
	public:
		ENGINE_API ~FTimerManager();
		FTimerManager(const FTimerManager&) = delete;
		auto operator=(const FTimerManager&) -> FTimerManager& = delete;

		// Registration is allowed before play. Invalid input or a closing World returns an invalid handle.
		// Delay is finite and nonnegative; Interval == 0 is one-shot, otherwise positive.
		// New timers never execute in the World tick that registered them.
		ENGINE_API auto SetTimer(double Delay, TMoveOnlyFunction<void()> Callback, double Interval = 0.0) -> FTimerHandle;
		ENGINE_API auto SetTimerForNextTick(TMoveOnlyFunction<void()> Callback) -> FTimerHandle;
		// Only the weak owner must resolve at dispatch. Its play state and World are independent of this timer.
		ENGINE_API auto SetTimerForObject(DObject* Owner, double Delay,
			TMoveOnlyFunction<void(DObject&)> Callback, double Interval = 0.0) -> FTimerHandle;
		ENGINE_API auto SetTimerForObjectNextTick(DObject* Owner, TMoveOnlyFunction<void(DObject&)> Callback) -> FTimerHandle;
		// Invalidates the supplied handle even if the timer has expired.
		ENGINE_API auto ClearTimer(FTimerHandle& Handle) -> void;
		ENGINE_API auto ClearAllTimersForObject(const DObject* Owner) -> void;
		ENGINE_API auto PauseTimer(FTimerHandle Handle) -> bool;
		// Resuming retains remaining time and waits until at least the next unpaused World tick.
		ENGINE_API auto UnpauseTimer(FTimerHandle Handle) -> bool;
		// Paused timers exist but are not active.
		ENGINE_API auto IsTimerActive(FTimerHandle Handle) const -> bool;
		ENGINE_API auto IsTimerPaused(FTimerHandle Handle) const -> bool;
		// Empty for stale handles. Paused timers report their frozen remaining time.
		ENGINE_API auto GetTimerRemaining(FTimerHandle Handle) const -> std::optional<double>;
		ENGINE_API auto GetGameTimeSeconds() const -> double;

	private:
		ENGINE_API explicit FTimerManager(DWorld& InWorld);
		struct FState;
		std::unique_ptr<FState> State;
		auto Add(double Delay, double Interval, DObject* Owner,
			TMoveOnlyFunction<void(DObject*)> Callback) -> FTimerHandle;
		auto StartFrame(double DeltaSeconds) -> void;
		auto Dispatch() -> void;
		auto Reset() -> void;
		friend class DWorld;
	};
}
