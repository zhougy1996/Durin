#pragma once

#include "Misc/CoreStd.h"
#include "Misc/PreprocessorHelper.h"
#include "Misc/CoreTypes.h"
#include "Misc/CoreMiscDefines.h"

#include "Threading/Private/TaskBase.h"

namespace Durin::Tasks
{

	namespace Detail
	{
		[[noreturn]] CORE_API auto FailTaskAllocation() -> void;
	}

	enum class EParallelForFlags : uint8 { None, ForceSingleThread };

	// Synchronously visits [0, Num). A positive minimum batch size overrides automatic batching.
	CORE_API auto ParallelFor(const char* Name, uint64 Num, FParallelForFunction Body,
		EParallelForFlags Flags = EParallelForFlags::None, FTaskAttribution Attribution = {}) -> void;
	CORE_API auto ParallelFor(const char* Name, uint64 Num, uint64 MinBatchSize, FParallelForFunction Body,
		EParallelForFlags Flags = EParallelForFlags::None, FTaskAttribution Attribution = {}) -> void;

	// Completion dependency only: does not forward cancellation or failure to either task.
	// Must be called from a running task body; its worker is free after the body returns.
	CORE_API auto AddNested(const FTask& Task) -> void;

	namespace Detail
	{
		template<typename T> concept CTaskDependency = std::convertible_to<const std::remove_cvref_t<T>&, FTask>;
		template<CTaskDependency T> auto DependencyHandle(const T& Task) -> FTask
		{ return Task; }

		template<typename R> concept CTaskDependencyCollection = std::ranges::input_range<const R>
			&& CTaskDependency<std::ranges::range_reference_t<const R>>;

		template<typename T> concept CTaskPrerequisites = CTaskDependency<T>
			|| (CTaskDependencyCollection<T> && std::ranges::sized_range<const T>);

	}

	// Explicit one-shot signal, optionally joined with other completion dependencies.
	// Scheduler-independent: creation and signaling require no running scheduler.
	// Copies share one node, which must complete before its final reference is released.
	class FTaskEvent : public Private::FTaskHandle
	{
	public:
		CORE_API explicit FTaskEvent(const char* DebugName);
		// The caller must finish registering prerequisites before triggering this event.
		auto AddPrerequisites(const FTask& Input) -> void { AddPrerequisites(std::span(&Input, 1)); }
		template<Detail::CTaskDependencyCollection R> requires std::ranges::sized_range<const R>
		auto AddPrerequisites(const R& Inputs) -> void
		{
			const size_t Count = std::ranges::size(Inputs);
			if (Count == 0) return;
			const auto Node = State;
			require(Node && Node->Event);
			Node->AddPrerequisites(Inputs, Count);
		}
		CORE_API auto Trigger() -> void;
	};

	// Register all pending inputs before waiting can execute a caller's callback.
	template<Detail::CTaskDependencyCollection R> requires std::ranges::sized_range<const R>
	auto Wait(const R& Inputs, double TimeoutSeconds = std::numeric_limits<double>::infinity()) -> bool
	{
		auto It = std::ranges::begin(Inputs);
		const auto End = std::ranges::end(Inputs);
		for (; It != End; ++It)
		{
			const FTask First = Detail::DependencyHandle(*It);
			if (First.IsCompleted()) continue;
			if (!(TimeoutSeconds > 0)) return false;
			return Detail::WaitCollection([&](FTaskEvent& Join) {
				if constexpr (std::convertible_to<const R&, std::span<const FTask>>)
					Join.AddPrerequisites(std::span<const FTask>(Inputs));
				else
				{
					Join.AddPrerequisites(First);
					while (++It != End) Join.AddPrerequisites(Detail::DependencyHandle(*It));
				}
			}, TimeoutSeconds);
		}
		return true;
	}

	template<typename R> requires std::ranges::sized_range<const R> &&
		requires(const R& Inputs, size_t Index) { { Inputs[Index] } -> Detail::CTaskDependency; }
	auto WaitAny(const R& Inputs, double TimeoutSeconds = std::numeric_limits<double>::infinity()) -> int32
	{
		return Detail::WaitAnyCollection(std::ranges::size(Inputs),
			[&](size_t Index) -> FTask { return Detail::DependencyHandle(Inputs[Index]); }, TimeoutSeconds);
	}

	// Owns dependency handles, retaining their nodes and results. The returned
	// collection can be retained independently of the task/event facades.
	template<Detail::CTaskDependency... T>
	auto Prerequisites(const T&... Tasks) -> std::array<FTask, sizeof...(T)>
	{ return {Detail::DependencyHandle(Tasks)...}; }


	namespace Detail { struct FTaskAccess; }
	namespace Detail
	{
		template<typename T>
		class TTaskWithResult : public FTaskBase
		{
		public:
			explicit TTaskWithResult(size_t NodeBytes = sizeof(TTaskWithResult)) : FTaskBase(NodeBytes) {}
			~TTaskWithResult() override { if (bConstructed) std::destroy_at(std::addressof(Result)); }

			template<typename F>
			auto Construct(F&& Function) -> void
			{
				::new (const_cast<void*>(static_cast<const volatile void*>(std::addressof(Result)))) T(std::invoke(std::forward<F>(Function)));
				bConstructed = true;
			}
			auto GetResult() -> T& { return Result; }
		private:
			union { T Result; };
			bool bConstructed = false;
		};

		template<>
		class TTaskWithResult<void> : public FTaskBase
		{
		protected:
			explicit TTaskWithResult(size_t NodeBytes) : FTaskBase(NodeBytes) {}
		};

		template<typename F, typename T = std::invoke_result_t<F&>>
		class TExecutableTaskBase final : public TTaskWithResult<T>
		{
		public:
			template<typename U>
			explicit TExecutableTaskBase(U&& Function)
				: TTaskWithResult<T>(sizeof(TExecutableTaskBase)), Body(std::in_place, std::forward<U>(Function)) {}

			auto ExecuteBody() -> void override
			{
				if constexpr (std::is_void_v<T>) std::invoke(*Body);
				else this->Construct(*Body);

				// Hand the slot to its next task before retiring user captures.
				auto LimiterLifetime = this->CompleteConcurrencyWork();
				Body.reset();
			}
		private:
			std::optional<F> Body;
		};
	}

	// Copyable handles share the task node and its result. Erased FTask handles
	// retain the same result lifetime without exposing a typed accessor.
	template<typename T>
	class TTask
	{
	public:
		TTask() = default;
		TTask(const TTask&) = default;
		TTask(TTask&&) noexcept = default;
		auto operator=(const TTask&) -> TTask& = default;
		auto operator=(TTask&&) noexcept -> TTask& = default;
		// Erasure copies or transfers observation, never exposes a writable base subobject.
		operator FTask() const & { return Handle; }
		operator FTask() && { return std::move(Handle); }
		auto IsValid() const -> bool { return Handle.IsValid(); }
		auto IsCompleted() const -> bool { return Handle.IsCompleted(); }
		auto GetDebugName() const -> const char* { return Handle.GetDebugName(); }
		auto GetTaskId() const -> uint64 { return Handle.GetTaskId(); }
		auto GetPriority() const -> ETaskPriority { return Handle.GetPriority(); }
		auto GetTarget() const -> ETaskThread { return Handle.GetTarget(); }
		auto Wait() const -> bool { return Handle.Wait(); }
		auto Wait(double TimeoutSeconds) const -> bool { return Handle.Wait(TimeoutSeconds); }
		auto TryRetractAndExecute() const -> bool { return Handle.TryRetractAndExecute(); }
		// Moving from this reference is an explicit mutation visible to all aliases.
		// Callers synchronize mutations of a shared result.
		auto GetResult() const -> std::add_lvalue_reference_t<T> requires (!std::is_void_v<T>)
		{
			const TTask Original = *this;
			require(Original.IsValid());
			Original.Wait();
			return static_cast<Detail::TTaskWithResult<T>&>(Durin::Private::FTaskRuntimeAccess::GetNode(Original.Handle)).GetResult();
		}
	private:
		friend struct Detail::FTaskAccess;
		FTask Handle;
	};

	namespace Detail
	{
		struct FTaskAccess
		{
			template<typename T> static auto Make(FTask Handle) -> TTask<T>
			{
				TTask<T> Task;
				Task.Handle = std::move(Handle);
				return Task;
			}
		};
	}

	// Publishes an existing value without submitting work or requiring a scheduler.
	template<typename T>
	auto MakeCompletedTask(T Value, const char* Name = "CompletedTask") -> TTask<T>
	{
		try
		{
			auto Node = MakeRefCount<Detail::TTaskWithResult<T>>();
			Node->Construct([&Value]() -> T&& { return std::move(Value); });
			auto Handle = Node->InitEvent(Name);
			Durin::Private::FTaskRuntimeAccess::TriggerTaskEvent(Handle);
			return Detail::FTaskAccess::Make<T>(std::move(Handle));
		}
		catch (const std::bad_alloc&) { Detail::FailTaskAllocation(); }
	}

	namespace Detail
	{
		template<typename F, CTaskPrerequisites R, typename T = std::invoke_result_t<std::decay_t<F>&>>
		requires (!std::is_reference_v<T>)
		auto LaunchAfter(const char* Name, F&& Function, const R& Inputs, FTaskLaunchOptions Launch)
			-> TTask<T>
		{
			try
			{
				Launch.EstimatedPayloadBytes = sizeof(std::decay_t<F>);
				auto Node = MakeRefCount<TExecutableTaskBase<std::decay_t<F>, T>>(std::forward<F>(Function));
				if constexpr (CTaskDependency<R>)
				{
					const FTask& Handle = Inputs;
					return FTaskAccess::Make<T>(Node->Launch(Name, Launch, std::span(&Handle, 1)));
				}
				else
					return FTaskAccess::Make<T>(Node->Launch(Name, Launch, Inputs));
			}
			catch (const std::bad_alloc&) { FailTaskAllocation(); }
		}

		template<typename F>
		auto LaunchTaskImpl(const char* Name, F&& Function, FTaskLaunchOptions Launch)
		{
			return LaunchAfter(Name, std::forward<F>(Function), std::span<const FTask>{}, std::move(Launch));
		}
	}

	template<typename F>
	auto Launch(const char* Name, F&& Function,
		ETaskPriority Schedule = ETaskPriority::PoolNormal, FTaskAttribution Attribution = {})
	{
		return Detail::LaunchTaskImpl(Name, std::forward<F>(Function),
			FTaskLaunchOptions::ForPriority(Schedule, Attribution));
	}

	template<typename F>
	auto LaunchBlockingIO(const char* Name, F&& Function,
		EQueuedWorkPriority Priority = EQueuedWorkPriority::Normal, FTaskAttribution Attribution = {})
	{
		return Detail::LaunchTaskImpl(Name, std::forward<F>(Function),
			{.Attribution = Attribution, .Target = ETaskThread::BlockingIO, .Priority = Priority});
	}


	template<typename F, Detail::CTaskPrerequisites R>
	auto Launch(const char* Name, F&& Function, const R& Inputs,
		ETaskPriority Schedule = ETaskPriority::PoolNormal, FTaskAttribution Attribution = {})
	{
		return Detail::LaunchAfter(Name, std::forward<F>(Function), Inputs,
			FTaskLaunchOptions::ForPriority(Schedule, Attribution));
	}

	template<typename F, Detail::CTaskPrerequisites R>
	auto LaunchBlockingIO(const char* Name, F&& Function, const R& Inputs,
		EQueuedWorkPriority Priority = EQueuedWorkPriority::Normal, FTaskAttribution Attribution = {})
	{
		return Detail::LaunchAfter(Name, std::forward<F>(Function), Inputs,
			{.Attribution = Attribution, .Target = ETaskThread::BlockingIO, .Priority = Priority});
	}


	template<typename F>
	auto Launch(const char* Name, F&& Function, FTaskAttribution Attribution)
	{
		return Launch(Name, std::forward<F>(Function), ETaskPriority::PoolNormal, Attribution);
	}
}
