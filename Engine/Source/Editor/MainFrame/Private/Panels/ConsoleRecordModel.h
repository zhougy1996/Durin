#pragma once

#include "CoreMinimal.h"

#include "Logging/Logger.h"

namespace Durin::MainFrame
{
	// Use the scroll position after input but before appending or reflowing rows.
	inline auto ShouldFollowConsole(float ScrollY, float PreviousMaxY, bool AutoScroll, bool Changed) -> bool
	{
		return AutoScroll && Changed && ScrollY >= PreviousMaxY - 2.0f;
	}

	// Distinguishes log output from command history and command results.
	enum class EConsoleRecordType
	{
		Log,
		Command,
		Result,
		HistoryGap,
		Error
	};

	enum class EConsoleIssue { None, Warning, Error };

	// Stores one timestamped, searchable console entry.
	struct FConsoleRecord
	{
		EConsoleRecordType Type = EConsoleRecordType::Log;
		FLogRecord Log;
		std::string Text;
		uint64 Id = 0;

		auto Issue() const -> EConsoleIssue;
		auto Matches(ELogLevel Minimum, std::string_view Search) const -> bool;
	};

	// Builds a bounded filtered view over editor console history.
	class FConsoleRecordModel
	{
	public:
		static constexpr size_t MaxRecords = 5000;
		static constexpr size_t LogLevelCount = static_cast<size_t>(ELogLevel::Fatal) + 1;

		auto AddLog(FLogRecord Record) -> void;
		auto AddText(EConsoleRecordType Type, std::string Text) -> void;
		auto SetHistoryGap(uint64 EvictedRecordCount) -> void;
		auto Clear() -> void;
		auto GetRecords() const -> const std::deque<FConsoleRecord>& { return Records; }

	private:
		auto FinishAppend() -> void;

		std::deque<FConsoleRecord> Records;
		uint64 NextId = 1;
	};
} // namespace Durin::MainFrame
