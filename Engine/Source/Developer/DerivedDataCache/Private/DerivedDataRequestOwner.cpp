#include "DerivedDataRequestOwner.h"
#include "Tasks/TaskPriority.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin::DerivedData
{
	namespace Private
	{
		class FRequestOwnerShared final : public IRequestOwner, public IRequest
		{
		public:
			explicit FRequestOwnerShared(ERequestPriority Value)
				: Priority(Value) { AddRef(); }
			auto Begin(IRequest* Request) -> void override
			{
				ERequestPriority Value;
				{
					std::lock_guard Lock(Mutex);
					require(Request && (Barriers || !BeginExecuted));
					Requests.emplace_back(Request);
					AddRef();
					BeginExecuted = true;
					if (!PriorityChangedInBarrier) return;
					Value = GetPriority();
				}
				// Only a late registration needs to catch up with changes during replay.
				try
				{
					for (;;)
					{
						Request->SetPriority(Value);
						std::lock_guard Lock(Mutex);
						const auto Current = GetPriority();
						if (Current == Value) break;
						Value = Current;
					}
				}
				catch (...) { End(Request); throw; }
			}
			auto End(IRequest* Request) -> TRefCountPtr<IRequest> override
			{
				TRefCountPtr<IRequest> Retained;
				{
					std::lock_guard Lock(Mutex);
					const auto It = std::ranges::find(Requests, Request, &TRefCountPtr<IRequest>::GetReference);
					require(It != Requests.end());
					It->Swap(Requests.back());
					Retained = std::move(Requests.back());
					Requests.pop_back();
				}
				Release();
				return Retained;
			}
			auto BeginBarrier(const FRequestBarrier& Barrier) -> void override
			{
				std::lock_guard Lock(Mutex); AddRef(); ++Barriers;
				if (Barrier.GetFlags() == ERequestBarrierFlags::Priority) ++PriorityBarriers;
			}
			auto EndBarrier(const FRequestBarrier& Barrier) -> void override
			{
				bool Last;
				{
					std::lock_guard Lock(Mutex);
					require(Barriers);
					if (Barrier.GetFlags() == ERequestBarrierFlags::Priority && --PriorityBarriers == 0)
						PriorityChangedInBarrier = false;
					Last = --Barriers == 0;
				}
				if (Last) BarrierEnded.notify_all();
				Release();
			}
			auto IsCanceled() const -> bool override { return Canceled.load(std::memory_order_relaxed); }
			auto GetPriority() const -> ERequestPriority override { return Priority.load(std::memory_order_relaxed); }
			auto SetPriority(ERequestPriority Value) -> void override
			{
				std::vector<TRefCountPtr<IRequest>> Snapshot;
				{
					std::lock_guard Lock(Mutex);
					if (GetPriority() == Value) return;
					Snapshot = Requests;
					Priority.store(Value, std::memory_order_relaxed);
					PriorityChangedInBarrier = PriorityBarriers != 0;
				}
				for (const auto& Request : Snapshot) Request->SetPriority(Value);
			}
			auto Cancel() -> void override { Canceled = true; Drain(true); }
			auto Wait() -> void override { Drain(false); }
			auto Poll() const -> bool { std::lock_guard Lock(Mutex); return !Barriers && Requests.empty(); }
			auto KeepAlive() -> void { Retain = true; }
			auto Destroy() -> void { if (!Retain) Cancel(); Release(); }
		private:
			auto Drain(bool Canceling) -> void
			{
				for (;;)
				{
					std::unique_lock Lock(Mutex);
					if (Requests.empty())
					{
						if (!Barriers) return;
						requiref(!FRequestBarrier::HasBarrierForOwnerOnCallingThread(*this), "Request owners must be waited outside their callbacks or barriers.");
						BarrierEnded.wait(Lock);
						continue;
					}
					auto Request = Requests.back();
					Lock.unlock();
					if (Canceling) Request->Cancel();
					else Request->Wait();
				}
			}
			mutable std::mutex Mutex;
			std::condition_variable BarrierEnded;
			std::vector<TRefCountPtr<IRequest>> Requests;
			uint32 Barriers = 0, PriorityBarriers = 0;
			bool BeginExecuted = false, PriorityChangedInBarrier = false;
			std::atomic<ERequestPriority> Priority;
			std::atomic_bool Canceled = false, Retain = false;
		};
	}
	namespace
	{
		auto ToTaskPriority(ERequestPriority Priority) -> Tasks::ETaskPriority
		{
			switch (Priority)
			{
			case ERequestPriority::High: return Tasks::ETaskPriority::High;
			case ERequestPriority::Low: return Tasks::ETaskPriority::BackgroundLow;
			default: return Tasks::ETaskPriority::Normal;
			}
		}

		auto ToSharedOwner(IRequestOwner& Owner) -> Private::FRequestOwnerShared& { return static_cast<Private::FRequestOwnerShared&>(Owner); }
	}
	static thread_local FRequestBarrier* RequestBarriersByThread = nullptr;
	FRequestBarrier::FRequestBarrier(IRequestOwner& Owner, ERequestBarrierFlags Flags)
		: Owner(Owner), NextOnThread(RequestBarriersByThread), Flags(Flags)
	{ RequestBarriersByThread = this; Owner.BeginBarrier(*this); }
	FRequestBarrier::~FRequestBarrier()
	{ Owner.EndBarrier(*this); require(RequestBarriersByThread == this); RequestBarriersByThread = NextOnThread; }
	auto FRequestBarrier::HasBarrierForOwnerOnCallingThread(IRequestOwner& Owner) -> bool
	{ for (auto* It = RequestBarriersByThread; It; It = It->NextOnThread) if (&It->Owner == &Owner) return true; return false; }
	IRequestOwner::~IRequestOwner() = default;
	auto FRequestOwner::FDeleteOwner::operator()(IRequestOwner* Owner) const -> void { ToSharedOwner(*Owner).Destroy(); }
	FRequestOwner::FRequestOwner(ERequestPriority Priority)
		: Owner(new Private::FRequestOwnerShared(Priority)) {}
	FRequestOwner::~FRequestOwner() = default;
	FRequestOwner::FRequestOwner(FRequestOwner&& Other) noexcept = default;
	auto FRequestOwner::operator=(FRequestOwner&& Other) noexcept -> FRequestOwner& = default;
	auto FRequestOwner::KeepAlive() -> void { ToSharedOwner(*Owner).KeepAlive(); }
	FRequestOwner::operator IRequestOwner&() const { require(Owner); return *Owner; }
	FRequestOwner::operator IRequest*() const { require(Owner); return &ToSharedOwner(*Owner); }
	auto FRequestOwner::Cancel() -> void { ToSharedOwner(*Owner).Cancel(); }
	auto FRequestOwner::Wait() const -> void { ToSharedOwner(*Owner).Wait(); }
	auto FRequestOwner::Poll() const -> bool { return ToSharedOwner(*Owner).Poll(); }
	auto FRequestOwner::SetPriority(ERequestPriority Value) -> void { ToSharedOwner(*Owner).SetPriority(Value); }
	auto FRequestOwner::GetPriority() const -> ERequestPriority { return Owner->GetPriority(); }
	auto FRequestOwner::IsCanceled() const -> bool { return Owner->IsCanceled(); }
	auto FRequestOwner::LaunchTask(std::string_view Name, TMoveOnlyFunction<void()>&& Work) -> void { Owner->LaunchTask(Name, std::move(Work)); }

	auto IRequestOwner::LaunchTask(std::string_view Name, TMoveOnlyFunction<void()>&& Work) -> void
	{
		struct FTaskRequest final : IRequest
		{
			Tasks::FTask Task;
			auto Cancel() -> void override { Wait(); }
			auto Wait() -> void override { requiref(Task.Wait(), "Requests must be waited outside their callbacks."); }
			auto SetPriority(ERequestPriority) -> void override {}
		};
		if (!IsTaskSchedulerRunning()) { FRequestBarrier Barrier(*this, ERequestBarrierFlags::Priority); Work(); return; }
		Tasks::FTaskEvent Published("LaunchTaskRequest");
		auto Request = MakeRefCount<FTaskRequest>();
		const std::string DebugName(Name);
		const auto TaskPriority = ToTaskPriority(GetPriority());
		Request->Task = Tasks::Launch(DebugName.c_str(),
			[this, Request, Work = std::move(Work)]() mutable { End(Request, Work); },
			Published, TaskPriority);
		Begin(Request);
		Published.Trigger();
	}
}
