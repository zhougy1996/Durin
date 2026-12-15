#pragma once

#include "Tasks/TaskScheduler.h"
#include "Threading/Private/EventCount.h"

namespace Durin
{
	class FTaskScheduler final
	{
	public:
		static auto Get() -> FTaskScheduler&
		{
			static FTaskScheduler Singleton;
			return Singleton;
		}
		auto Start(const FTaskSchedulerConfig& Config) -> bool;
		static auto GetForAdmission(const char* TaskName) -> FTaskScheduler&;
		// Accepted limiter items participate in shutdown drain until capture retirement.
		static auto AdmitLimiterItem(Tasks::ETaskPriority Priority) -> void;
		auto RetireLimiterItem() -> void;
		auto RecordAdmission(Tasks::ETaskThread Target) -> void;
		auto Shutdown() -> void;
		auto OnTaskTerminal(Tasks::ETaskThread Target) -> void;
		auto GetConfig() const -> FTaskSchedulerConfig;
		auto GetTrackedTaskCount() const -> uint64;
		auto GetTrackedTaskCount(Tasks::ETaskThread Target) const -> uint64;

	private:
		FTaskScheduler() = default;
		auto GetActiveTaskCount() const -> uint64;
		auto ReportShutdownLongWait() -> void;

		Private::FEventCount Quiescence;
		std::atomic<uint64> LimiterItems = 0;
		float OversubscriptionRatio = 0;
		static constexpr size_t ExecutorCount = static_cast<size_t>(Tasks::ETaskThread::RHIThread_Local) + 1;
		std::array<std::atomic<uint64>, ExecutorCount> ExecutorTaskCounts{};
	};
} // namespace Durin
