#pragma once

#include "CoreMinimal.h"
#include "DerivedDataCacheAPI.h"
#include "DerivedDataRequest.h"

namespace Durin::DerivedData
{
	class IRequestOwner;

	// Keep a shared job reference in deferred work and register that work with the request owner.
	class IBuildJob : public std::enable_shared_from_this<IBuildJob>
	{
	public:
		virtual ~IBuildJob() = default;
		virtual auto GetFunction() const -> std::string_view = 0;
		virtual auto StepExecution() -> void = 0;
		virtual auto SetError(std::string Diagnostic) -> void = 0;
	};

	// Each scheduled phase must advance the job exactly once, or end it with an error.
	class IBuildJobSchedule
	{
	public:
		virtual ~IBuildJobSchedule() = default;
		virtual auto ScheduleResolveInputMeta() -> void = 0;
		virtual auto ScheduleResolveKey() -> void = 0;
		virtual auto ScheduleCacheQuery() -> void = 0;
		virtual auto ScheduleValidateCacheHit() -> void = 0;
		virtual auto ScheduleResolveInputData() -> void = 0;
		virtual auto ScheduleExecuteLocal() -> void = 0;
		virtual auto ScheduleCacheStore() -> void = 0;
		// Called once before completion, including when an inline phase finishes the job reentrantly.
		virtual auto EndJob() noexcept -> void = 0;
	};

	class IBuildScheduler
	{
	public:
		virtual ~IBuildScheduler() = default;
		// Return the schedule before advancing any phase. A null schedule rejects the job.
		virtual auto BeginJob(IBuildJob& Job, IRequestOwner& Owner) -> std::unique_ptr<IBuildJobSchedule> = 0;
	};

	DERIVEDDATACACHE_API auto CreateInlineBuildScheduler() -> std::shared_ptr<IBuildScheduler>;
	// Borrows the running Core task system; creates no threads or memory reservations.
	DERIVEDDATACACHE_API auto CreateTaskBuildScheduler() -> std::shared_ptr<IBuildScheduler>;
}
