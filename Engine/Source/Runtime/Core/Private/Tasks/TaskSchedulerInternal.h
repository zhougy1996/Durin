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
		auto RecordAdmission(Tasks::ETaskThread Target) -> bool;
		auto Shutdown() -> void;
		auto OnTaskTerminal(Tasks::ETaskThread Target) -> void;
		auto GetConfig() const -> FTaskSchedulerConfig;
		auto GetTrackedTaskCount() const -> uint64 { return CurrentTrackedTaskCount.load(); }
		auto GetExecutorDiagnostics(Tasks::ETaskThread Target) const -> FTaskExecutorDiagnostics;

	private:
		FTaskScheduler() = default;
		auto GetActiveTaskCount() const -> uint64;
		auto ReportShutdownLongWait() -> void;

		Private::FEventCount Quiescence;
		std::atomic<uint64> CurrentTrackedTaskCount = 0;
		std::atomic<uint64> LimiterItems = 0;
		float OversubscriptionRatio = 0;
		struct FExecutorCounters
		{
			std::atomic<uint64> CurrentNodes{}, OverloadCrossings{};
		};
		std::array<FExecutorCounters, static_cast<size_t>(Tasks::ETaskThread::RHIThread_Local) + 1> ExecutorStorage;
		uint64 TaskWarningThreshold = 0;
	};
} // namespace Durin
