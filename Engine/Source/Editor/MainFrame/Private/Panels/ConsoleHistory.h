#pragma once

#include "CoreMinimal.h"

#include "Logging/Logger.h"
#include "Console/ConsoleCommand.h"
#include "Delegates/Delegate.h"

namespace Durin::MainFrame
{
	// Distinguishes log output from command history and command results.
	enum class EConsoleRecordType
	{
		Log,
		Command,
		Result,
		Warning,
		Error
	};

	enum class EConsoleIssue { None, Warning, Error };

	// A row ID stays unique across eviction and clear within one history.
	struct FConsoleRecord
	{
		EConsoleRecordType Type = EConsoleRecordType::Log;
		FLogRecord Log;
		std::string Text;
		uint64 Id = 0;

		auto Issue() const -> EConsoleIssue;
	};

	// Owns the combined Console rows and counts important logs since the last read.
	class FConsoleHistory
	{
	public:
		static constexpr size_t MaxRecords = 5000;

		TMulticastDelegate<void()> OnChanged;
		auto AddLogs(FPendingLogs Batch) -> void;
		auto AddResult(const FConsoleCommandResult& Result) -> void;
		auto AddText(EConsoleRecordType Type, std::string_view Text) -> void;
		auto Clear() -> void;
		auto MarkRead() -> void { UnreadCount = 0; }
		auto GetUnreadCount() const -> uint32 { return UnreadCount; }
		auto GetRecords() const -> const std::deque<FConsoleRecord>& { return Records; }

	private:
		auto Append(FConsoleRecord&& Row) -> void;

		std::deque<FConsoleRecord> Records;
		uint64 NextId = 1;
		uint32 UnreadCount = 0;
	};
} // namespace Durin::MainFrame
