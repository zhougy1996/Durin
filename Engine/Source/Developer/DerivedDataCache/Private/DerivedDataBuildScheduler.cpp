#include "BuildSchedulerPrivate.h"
#include "DerivedDataRequestOwner.h"

namespace Durin::DerivedData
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

	namespace
	{
		class FJobSchedule final : public IBuildJobSchedule
		{
		public:
			FJobSchedule(IBuildJob& InJob, IRequestOwner* InWorkerOwner)
				: Job(InJob), WorkerOwner(InWorkerOwner) {}
			auto ScheduleResolveInputMeta() -> void override { Dispatch(); }
			auto ScheduleResolveKey() -> void override { Dispatch(); }
			auto ScheduleCacheQuery() -> void override { Job.StepExecution(); }
			auto ScheduleValidateCacheHit() -> void override { Dispatch(); }
			auto ScheduleResolveInputData() -> void override { Dispatch(); }
			auto ScheduleExecuteLocal() -> void override { Dispatch(); }
			auto ScheduleCacheStore() -> void override { Job.StepExecution(); }
			auto EndJob() noexcept -> void override {}
		private:
			IBuildJob& Job;
			IRequestOwner* WorkerOwner;
			auto Dispatch() -> void
			{
				if (WorkerOwner)
					WorkerOwner->LaunchTask(Job.GetFunction(), [Keep = Job.shared_from_this()] { Keep->StepExecution(); });
				else
					Job.StepExecution();
			}
		};

		class FDefaultBuildScheduler final : public IBuildScheduler
		{
		public:
			explicit FDefaultBuildScheduler(bool Inline) : bInline(Inline) {}
			auto BeginJob(IBuildJob& Job, IRequestOwner& Owner) -> std::unique_ptr<IBuildJobSchedule> override
			{
				return std::make_unique<FJobSchedule>(Job, bInline ? nullptr : &Owner);
			}
		private:
			bool bInline;
		};
	}

	auto CreateInlineBuildScheduler() -> std::shared_ptr<IBuildScheduler>
	{ return std::make_shared<FDefaultBuildScheduler>(true); }

	auto CreateTaskBuildScheduler() -> std::shared_ptr<IBuildScheduler>
	{ return std::make_shared<FDefaultBuildScheduler>(false); }
}
