#include "Panels/ConsoleHistory.h"

namespace Durin::MainFrame
{
	auto FConsoleRecord::Issue() const -> EConsoleIssue
	{
		if (Type == EConsoleRecordType::Error || (Type == EConsoleRecordType::Log && Log.Level >= ELogLevel::Error))
			return EConsoleIssue::Error;
		if (Type == EConsoleRecordType::Warning || (Type == EConsoleRecordType::Log && Log.Level == ELogLevel::Warn))
			return EConsoleIssue::Warning;
		return EConsoleIssue::None;
	}

	auto FConsoleHistory::AddLogs(FPendingLogs Batch) -> void
	{
		if (Batch.Records.empty() && !Batch.Skipped) return;
		for (auto& Record : Batch.Records)
		{
			if (Record.Level >= ELogLevel::Warn && UnreadCount < 999) ++UnreadCount;
			Append({EConsoleRecordType::Log, std::move(Record), {}});
		}
		if (Batch.Skipped)
			Append({EConsoleRecordType::Warning, {}, std::format("Console skipped {} pending log records.", Batch.Skipped)});
		OnChanged.Broadcast();
	}

	auto FConsoleHistory::AddResult(const FConsoleCommandResult& Result) -> void
	{
		if (!Result.Message.empty())
			AddText(Result.bSuccess ? EConsoleRecordType::Result : EConsoleRecordType::Error, Result.Message);
	}

	auto FConsoleHistory::AddText(EConsoleRecordType Type, std::string_view Text) -> void
	{
		do
		{
			const auto End = Text.find('\n');
			auto Line = Text.substr(0, End);
			if (Line.ends_with('\r')) Line.remove_suffix(1);
			Append({Type, {}, std::string(Line)});
			if (End == Text.npos) break;
			Text.remove_prefix(End + 1);
		} while (!Text.empty());
		OnChanged.Broadcast();
	}

	auto FConsoleHistory::Clear() -> void
	{
		Records.clear();
		MarkRead();
		OnChanged.Broadcast();
	}

	auto FConsoleHistory::Append(FConsoleRecord&& Row) -> void
	{
		Row.Id = NextId++;
		Records.push_back(std::move(Row));
		if (Records.size() > MaxRecords) Records.pop_front();
	}
} // namespace Durin::MainFrame
