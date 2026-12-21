#include "Engine/TimerManager.h"
#include "Engine/World.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/WeakObjectPtr.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		auto RequireTimerThread() -> void { require(!GIsGameThreadIdInitialized || IsInGameThread()); }
	}

	struct FTimerManager::FState
	{
		enum class EStatus { Pending, Active, Paused, Executing, ActivePendingRemoval };
		struct FTimer
		{
			FTimerHandle Handle;
			FWeakObjectPtr Owner;
			TMoveOnlyFunction<void(DObject*)> Callback;
			double Deadline = 0.0; // Remaining time while paused.
			double Interval = 0.0;
			EStatus Status = EStatus::Pending;
		};
		DWorld& World;
		double Time = 0.0;
		std::vector<FTimer> Slots;
		std::vector<uint32> FreeSlots;
		std::set<FTimerHandle> Pending;
		std::vector<FTimerHandle> Heap;

		explicit FState(DWorld& InWorld) : World(InWorld) {}
		auto Find(FTimerHandle Handle) -> FTimer*
		{
			RequireTimerThread();
			if (!Handle.IsValid() || Handle.GetIndex() >= Slots.size()) return nullptr;
			auto& Timer = Slots[Handle.GetIndex()];
			return Timer.Handle == Handle && Timer.Status != EStatus::ActivePendingRemoval ? &Timer : nullptr;
		}
		auto Later() const
		{
			return [this](FTimerHandle A, FTimerHandle B) {
				const double Left = Slots[A.GetIndex()].Deadline, Right = Slots[B.GetIndex()].Deadline;
				return Left == Right ? A > B : Left > Right;
			};
		}
		auto Activate(FTimerHandle Handle) -> void
		{
			Slots[Handle.GetIndex()].Status = EStatus::Active;
			Heap.push_back(Handle);
			std::push_heap(Heap.begin(), Heap.end(), Later());
		}
		auto Remove(FTimer& Timer) -> void
		{
			// Active heap entries still need their slot for deadline comparisons.
			if (Timer.Status == EStatus::Active) Timer.Status = EStatus::ActivePendingRemoval;
			else
			{
				if (Timer.Status == EStatus::Pending) Pending.erase(Timer.Handle);
				FreeSlots.push_back(Timer.Handle.GetIndex());
				Timer.Handle.Invalidate();
			}
			// A capture destructor may reenter the manager and reuse this slot.
			auto Retired = std::exchange(Timer.Callback, {});
		}
	};

	FTimerManager::FTimerManager(DWorld& InWorld) : State(std::make_unique<FState>(InWorld)) {}
	FTimerManager::~FTimerManager() = default;

	auto FTimerManager::Add(double Delay, double Interval, DObject* Owner,
		TMoveOnlyFunction<void(DObject*)> Callback) -> FTimerHandle
	{
		auto& S = *State;
		if (!std::isfinite(Delay) || Delay < 0.0 || !std::isfinite(Interval) || Interval < 0.0
			|| !std::isfinite(S.Time + Delay) || !S.World.IsLive()
			|| (Owner && !IsValid(Owner))) return {};
		uint32 Index;
		if (S.FreeSlots.empty())
		{
			if (S.Slots.size() >= FTimerHandle::MaxIndex) return {};
			Index = static_cast<uint32>(S.Slots.size());
			S.Slots.emplace_back();
		}
		else { Index = S.FreeSlots.back(); S.FreeSlots.pop_back(); }

		// All managers allocate on the game thread. Serials distinguish timers across Worlds.
		static uint64 LastAssignedSerialNumber = 0;
		if (++LastAssignedSerialNumber == FTimerHandle::MaxSerialNumber) LastAssignedSerialNumber = 1;
		FTimerHandle Handle;
		Handle.Value = (LastAssignedSerialNumber << FTimerHandle::IndexBits) | Index;
		S.Slots[Index] = {Handle, FWeakObjectPtr(Owner), std::move(Callback), S.Time + Delay, Interval};
		S.Pending.insert(Handle);
		return Handle;
	}

	auto FTimerManager::SetTimer(double Delay, TMoveOnlyFunction<void()> Callback, double Interval) -> FTimerHandle
	{
		RequireTimerThread();
		if (!Callback) return {};
		return Add(Delay, Interval, nullptr, [Callback = std::move(Callback)](DObject*) mutable { Callback(); });
	}
	auto FTimerManager::SetTimerForNextTick(TMoveOnlyFunction<void()> Callback) -> FTimerHandle
	{
		return SetTimer(0.0, std::move(Callback));
	}
	auto FTimerManager::SetTimerForObject(DObject* Owner, double Delay, TMoveOnlyFunction<void(DObject&)> Callback, double Interval) -> FTimerHandle
	{
		RequireTimerThread();
		if (!Owner || !Callback) return {};
		return Add(Delay, Interval, Owner, [Callback = std::move(Callback)](DObject* Target) mutable { Callback(*Target); });
	}
	auto FTimerManager::SetTimerForObjectNextTick(DObject* Owner, TMoveOnlyFunction<void(DObject&)> Callback) -> FTimerHandle
	{
		return SetTimerForObject(Owner, 0.0, std::move(Callback));
	}
	auto FTimerManager::ClearTimer(FTimerHandle& Handle) -> void
	{
		auto* Timer = State->Find(Handle);
		Handle.Invalidate();
		if (Timer) State->Remove(*Timer);
	}
	auto FTimerManager::ClearAllTimersForObject(const DObject* Owner) -> void
	{
		RequireTimerThread();
		if (!Owner) return;
		const auto Identity = FObjectKey(const_cast<DObject*>(Owner));
		std::vector<FTimerHandle> Handles;
		for (const auto& Timer : State->Slots)
			if (Timer.Handle.IsValid() && Timer.Owner.GetKey() == Identity) Handles.push_back(Timer.Handle);
		for (auto Handle : Handles) ClearTimer(Handle);
	}
	auto FTimerManager::PauseTimer(FTimerHandle Handle) -> bool
	{
		auto& S = *State;
		auto* Timer = S.Find(Handle);
		if (!Timer || Timer->Status == FState::EStatus::Paused) return false;
		if (Timer->Status == FState::EStatus::Active)
		{
			std::erase(S.Heap, Handle);
			std::make_heap(S.Heap.begin(), S.Heap.end(), S.Later());
		}
		else if (Timer->Status == FState::EStatus::Pending) S.Pending.erase(Handle);
		else if (Timer->Interval == 0.0) { S.Remove(*Timer); return true; }
		Timer->Deadline = std::max(0.0, Timer->Deadline - S.Time);
		Timer->Status = FState::EStatus::Paused;
		return true;
	}
	auto FTimerManager::UnpauseTimer(FTimerHandle Handle) -> bool
	{
		auto* Timer = State->Find(Handle);
		if (!Timer || Timer->Status != FState::EStatus::Paused || !std::isfinite(State->Time + Timer->Deadline)) return false;
		Timer->Deadline += State->Time;
		Timer->Status = FState::EStatus::Pending;
		State->Pending.insert(Handle);
		return true;
	}
	auto FTimerManager::IsTimerActive(FTimerHandle Handle) const -> bool
	{
		auto* Timer = State->Find(Handle);
		return Timer && Timer->Status != FState::EStatus::Paused;
	}
	auto FTimerManager::IsTimerPaused(FTimerHandle Handle) const -> bool
	{
		auto* Timer = State->Find(Handle);
		return Timer && Timer->Status == FState::EStatus::Paused;
	}
	auto FTimerManager::GetTimerRemaining(FTimerHandle Handle) const -> std::optional<double>
	{
		auto* Timer = State->Find(Handle);
		if (!Timer) return {};
		return Timer->Status == FState::EStatus::Paused ? Timer->Deadline : std::max(0.0, Timer->Deadline - State->Time);
	}
	auto FTimerManager::GetGameTimeSeconds() const -> double { RequireTimerThread(); return State->Time; }

	auto FTimerManager::StartFrame(double DeltaSeconds) -> void
	{
		RequireTimerThread();
		State->Time += DeltaSeconds;
		for (auto Handle : State->Pending) State->Activate(Handle);
		State->Pending.clear();
	}

	auto FTimerManager::Dispatch() -> void
	{
		RequireTimerThread();
		auto& S = *State;
		while (!S.Heap.empty() && S.World.IsLive())
		{
			auto Handle = S.Heap.front();
			auto* Timer = &S.Slots[Handle.GetIndex()];
			const bool bRemoved = Timer->Status == FState::EStatus::ActivePendingRemoval;
			if (!bRemoved && Timer->Deadline > S.Time) break;
			std::pop_heap(S.Heap.begin(), S.Heap.end(), S.Later());
			S.Heap.pop_back();
			if (bRemoved) { S.Remove(*Timer); continue; }
			Timer->Status = FState::EStatus::Executing;
			DObject* Owner = Timer->Owner.Get();
			if (!Owner && !Timer->Owner.GetKey().IsNull()) { S.Remove(*Timer); continue; }
			if (Timer->Interval > 0.0)
			{
				// Publish the next period before user code so self-pause preserves that remainder.
				const double Remainder = std::fmod(S.Time - Timer->Deadline, Timer->Interval);
				Timer->Deadline = S.Time + (Timer->Interval - Remainder);
				if (Timer->Deadline <= S.Time) Timer->Deadline = std::nextafter(S.Time, std::numeric_limits<double>::infinity());
			}
			// A callback can grow the slot array, cancel itself or reuse its own slot.
			auto Callback = std::move(Timer->Callback);
			try { Callback(Owner); }
			catch (...) { ClearTimer(Handle); throw; }
			Timer = S.Find(Handle);
			if (!Timer) continue;
			if (Timer->Interval == 0.0 || !std::isfinite(Timer->Deadline) || (Owner && !Timer->Owner.IsValid()))
			{
				S.Remove(*Timer);
				continue;
			}
			Timer->Callback = std::move(Callback);
			if (Timer->Status == FState::EStatus::Executing) S.Activate(Handle);
		}
	}

	auto FTimerManager::Reset() -> void
	{
		RequireTimerThread();
		auto Retired = std::exchange(State->Slots, {});
		State->FreeSlots.clear();
		State->Pending.clear();
		State->Heap.clear();
		State->Time = 0.0;
	}
}
