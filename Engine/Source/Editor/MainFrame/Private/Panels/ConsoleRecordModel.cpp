#include "Panels/ConsoleRecordModel.h"
#include "Misc/StringHelper.h"

namespace Durin::MainFrame
{
	auto FConsoleRecord::Issue() const -> EConsoleIssue
	{
		if (Type == EConsoleRecordType::Error || (Type == EConsoleRecordType::Log && Log.Level >= ELogLevel::Error))
			return EConsoleIssue::Error;
		if (Type == EConsoleRecordType::HistoryGap || (Type == EConsoleRecordType::Log && Log.Level == ELogLevel::Warn))
			return EConsoleIssue::Warning;
		return EConsoleIssue::None;
	}

	auto FConsoleRecord::Matches(ELogLevel Minimum, std::string_view Search) const -> bool
	{
		using StringUtils::ContainsInsensitive;
		if (Type != EConsoleRecordType::Log) return ContainsInsensitive(Text, Search);
		if (Log.Level < Minimum || Log.Level > ELogLevel::Fatal) return false;
		return ContainsInsensitive(Log.Module, Search) || ContainsInsensitive(Log.CategoryOverride, Search)
			|| ContainsInsensitive(Log.Message, Search);
	}

	auto FConsoleRecordModel::AddLog(FLogRecord Record) -> void
	{
		Records.push_back({EConsoleRecordType::Log, std::move(Record), {}});
		FinishAppend();
	}

	auto FConsoleRecordModel::AddText(EConsoleRecordType Type, std::string Text) -> void
	{
		size_t LineStart = 0;
		for (;;)
		{
			const size_t LineEnd = Text.find('\n', LineStart);
			std::string Line = Text.substr(LineStart, LineEnd - LineStart);
			if (!Line.empty() && Line.back() == '\r') Line.pop_back();
			Records.push_back({Type, {}, std::move(Line)});
			FinishAppend();
			if (LineEnd == std::string::npos || LineEnd + 1 == Text.size()) break;
			LineStart = LineEnd + 1;
		}
	}

	auto FConsoleRecordModel::SetHistoryGap(uint64 EvictedRecordCount) -> void
	{
		std::erase_if(Records, [](const FConsoleRecord& Record) { return Record.Type == EConsoleRecordType::HistoryGap; });
		if (EvictedRecordCount == 0) return;
		AddText(EConsoleRecordType::HistoryGap, std::format("Console skipped {} retained log records because logger history was evicted.", EvictedRecordCount));
	}

	auto FConsoleRecordModel::Clear() -> void
	{
		Records.clear();
	}

	auto FConsoleRecordModel::FinishAppend() -> void
	{
		Records.back().Id = NextId++;
		while (Records.size() > MaxRecords)
			Records.pop_front();
	}
} // namespace Durin::MainFrame
