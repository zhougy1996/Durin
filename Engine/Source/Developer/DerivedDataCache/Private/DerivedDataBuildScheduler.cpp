#include "BuildSchedulerPrivate.h"
#include "Threading/Task.h"

namespace Durin::DerivedData
{
	auto ToTaskPriority(ERequestPriority Priority) -> Tasks::ETaskPriority
	{
		switch (Priority)
		{
		case ERequestPriority::High: return Tasks::ETaskPriority::PoolHigh;
		case ERequestPriority::Low: return Tasks::ETaskPriority::PoolLow;
		default: return Tasks::ETaskPriority::PoolNormal;
		}
	}

	namespace
	{
		auto ToQueuedWorkPriority(ERequestPriority Priority) -> EQueuedWorkPriority
		{
			switch (Priority)
			{
			case ERequestPriority::High: return EQueuedWorkPriority::High;
			case ERequestPriority::Low: return EQueuedWorkPriority::Low;
			default: return EQueuedWorkPriority::Normal;
			}
		}

		class FInlineScheduler final : public IBuildScheduler
		{
		public:
			auto IsInline() const -> bool override { return true; }
			auto Schedule(const FBuildScheduleParams&, std::function<void()> Work)
				-> std::shared_ptr<IBuildScheduledWork> override
			{ Work(); return std::shared_ptr<IBuildScheduledWork>{}; }
		};
		class FTaskWork final : public IBuildScheduledWork
		{
		public:
			explicit FTaskWork(bool bInIO) : bIO(bInIO) {}
			const bool bIO;
			Tasks::FTask Task;
			auto SetPriority(ERequestPriority Priority) -> void override
			{
				if (bIO) Durin::Private::FTaskRuntimeAccess::SetBlockingIOPriority(Task, ToQueuedWorkPriority(Priority));
			}
			auto Wait() const -> ERequestWaitResult override
			{
				return Task.Wait()
					? ERequestWaitResult::Completed : ERequestWaitResult::WouldBlock;
			}
		};
		class FTaskScheduler final : public IBuildScheduler
		{
		public:
			explicit FTaskScheduler(bool IO = false) : IO(IO) {}
			auto IsInline() const -> bool override { return !IsTaskSchedulerRunning(); }
			auto Schedule(const FBuildScheduleParams& Params, std::function<void()> Work)
				-> std::shared_ptr<IBuildScheduledWork> override
			{
				if (!IsTaskSchedulerRunning()) { Work(); return std::shared_ptr<IBuildScheduledWork>{}; }
				auto Scheduled = std::make_shared<FTaskWork>(IO);

				const std::string Name(Params.FunctionName.empty() ? (IO ? "DerivedDataCacheIO" : "DerivedDataBuild") : Params.FunctionName);
				// The DDC owner owns work lifetime; queue pumps must not donate their Core scope.
				if (IO)
					Scheduled->Task = Tasks::LaunchBlockingIO(Name.c_str(), std::move(Work), ToQueuedWorkPriority(Params.Priority));
				else
					Scheduled->Task = Tasks::Launch(Name.c_str(), std::move(Work), ToTaskPriority(Params.Priority));
				return Scheduled;
			}
		private:
			bool IO;
		};
	}
	auto CreateInlineBuildScheduler() -> std::shared_ptr<IBuildScheduler>
	{ return std::make_shared<FInlineScheduler>(); }
	auto CreateTaskBuildScheduler() -> std::shared_ptr<IBuildScheduler>
	{ return std::make_shared<FTaskScheduler>(); }
	auto CreateTaskCacheScheduler() -> std::shared_ptr<IBuildScheduler>
	{ return std::make_shared<FTaskScheduler>(true); }
}
