#include "Threading/Future.h"
#include "Threading/Oversubscription.h"

namespace Durin
{
	FFutureReadiness::FFutureReadiness() : State(std::make_shared<std::atomic<bool>>(false)) {}

	namespace FuturePrivate
	{
		auto FState::GetState() const -> EFutureState { std::lock_guard Lock(Mutex); return State; }
		auto FState::Wait() const -> void
		{ WaitFor(std::chrono::steady_clock::duration::max()); }
		auto FState::WaitFor(std::chrono::steady_clock::duration Timeout) const -> bool
		{
			std::unique_lock Lock(Mutex);
			if (State != EFutureState::Pending) return true;
			if (Timeout <= std::chrono::steady_clock::duration::zero()) return false;
			LowLevelTasks::FOversubscriptionScope Blocking;
			const auto Ready = [&] { return State != EFutureState::Pending; };
			// A relative wait may add a later clock sample and overflow near time_point::max().
			using Clock = std::chrono::steady_clock;
			const auto Now = Clock::now();
			if (Timeout == Clock::duration::max() || Now >= Clock::time_point::max() - Timeout)
			{
				Changed.wait(Lock, Ready);
				return true;
			}
			return Changed.wait_until(Lock, Now + Timeout, Ready);
		}
		auto FState::GetFailure() const -> FFutureFailure
		{
			std::lock_guard Lock(Mutex);
			if (State != EFutureState::Failed) throw std::logic_error("Future has no failure.");
			return Failure;
		}
		auto FState::CheckSuccess() const -> void
		{
			Wait();
			if (GetState() == EFutureState::Succeeded) return;
			if (GetState() == EFutureState::Failed)
			{
				const auto Error = GetFailure();
				if (Error.Exception) std::rethrow_exception(Error.Exception);
				if (Error.Code == EFutureFailure::Abandoned) throw std::runtime_error("Promise abandoned.");
			}
			throw std::runtime_error("Future did not succeed.");
		}
		auto FState::Claim() -> bool
		{ std::lock_guard Lock(Mutex); return !std::exchange(Claimed, true); }
		auto FState::Publish(EFutureState Outcome, FFutureFailure Error) -> void
		{
			decltype(Observers) Pending;
			TMoveOnlyFunction<void()> Callback;
			{
				std::lock_guard Lock(Mutex);
				Failure = std::move(Error);
				State = Outcome;
				Pending.swap(Observers);
				Callback = std::move(Continuation);
			}
			Changed.notify_all();
			for (const auto& Weak : Pending)
				if (auto Callback = Weak.lock()) { try { (*Callback)(Outcome); } catch (...) {} }
			if (Callback) Callback();
		}
		auto FState::SetContinuation(TMoveOnlyFunction<void()>&& Callback) -> void
		{
			TMoveOnlyFunction<void()> Retired;
			bool Ready;
			{
				std::lock_guard Lock(Mutex);
				Ready = State != EFutureState::Pending;
				if (!Ready)
				{
					Retired = std::move(Continuation);
					Continuation = std::move(Callback);
				}
			}
			// Retire replaced captures outside the lock; promise destruction can reenter.
			if (Ready && Callback) Callback();
		}
		auto FState::Subscribe(std::function<void(EFutureState)> Callback) -> FFutureSubscription
		{
			if (!Callback) throw std::invalid_argument("Empty future observer.");
			FFutureSubscription Subscription;
			Subscription.Callback = std::make_shared<std::function<void(EFutureState)>>(std::move(Callback));
			EFutureState Outcome;
			{
				std::lock_guard Lock(Mutex);
				Outcome = State;
				if (State == EFutureState::Pending)
				{
					std::erase_if(Observers, [](const auto& Weak) { return Weak.expired(); });
					Observers.push_back(Subscription.Callback);
				}
			}
			if (Outcome != EFutureState::Pending)
			{ try { (*Subscription.Callback)(Outcome); } catch (...) {} }
			return Subscription;
		}
		auto FState::ObserveReady(const FFutureReadiness& Readiness) -> FFutureSubscription
		{ return Subscribe([Marker = Readiness.State](EFutureState) { Marker->store(true, std::memory_order_release); }); }
		auto FState::AddPin(std::shared_ptr<const void> Pin) -> void
		{ std::lock_guard Lock(Mutex); Pins.push_back(std::move(Pin)); }
	}
}
