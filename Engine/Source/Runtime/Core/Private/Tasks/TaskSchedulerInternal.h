#pragma once

#include "Tasks/TaskScheduler.h"
#include "Templates/RefCounting.h"
#include "Threading/Private/EventCount.h"

namespace Durin
{
	class FTaskBase;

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
		auto GetDiagnostics(bool bInRunning) -> FTaskSchedulerDiagnostics;
		static auto RecordWaitDuration(const TRefCountPtr<FTaskBase>& TaskState, const FTaskBase* Waiter,
			std::chrono::steady_clock::time_point Start) -> void;

	private:
		FTaskScheduler() = default;
		auto GetActiveTaskCount() const -> uint64;
		auto ReportShutdownLongWait() -> void;

		auto RecordLongWait(const char* WaiterName, const FTaskBase& Target, ETaskDiagnosticState State, uint64 ElapsedNanoseconds) -> void;
		auto SnapshotExecutorStorage() const -> decltype(FTaskSchedulerDiagnostics::ExecutorStorage);

		static auto UpdatePeak(std::atomic<uint64>& Peak, uint64 Value) -> void
		{
			auto Old = Peak.load(std::memory_order_relaxed);
			while (Old < Value && !Peak.compare_exchange_weak(Old, Value, std::memory_order_relaxed)) {}
		}

		Private::FEventCount Quiescence;
		std::atomic<uint64> CompletedTaskCount = 0;
		std::atomic<uint64> CurrentTrackedTaskCount = 0;
		std::atomic<uint64> LimiterItems = 0;
		std::atomic<uint64> PeakTrackedTaskCount = 0;
		std::atomic<uint64> LongWaitCount = 0;
		std::string LastLongWaiterName;
		std::string LastLongWaitTargetName;
		uint64 LastLongWaitTargetTaskId = 0;
		uint64 LastLongWaitElapsedNanoseconds = 0;
		ETaskDiagnosticState LastLongWaitTargetState = ETaskDiagnosticState::Invalid;
		float OversubscriptionRatio = 0;
		struct FExecutorCounters
		{
			std::atomic<uint64> CurrentNodes{}, OverloadCrossings{};
		};
		std::array<FExecutorCounters, std::tuple_size_v<decltype(FTaskSchedulerDiagnostics::ExecutorStorage)>> ExecutorStorage;
		uint64 TaskWarningThreshold = 0;
	};
} // namespace Durin
