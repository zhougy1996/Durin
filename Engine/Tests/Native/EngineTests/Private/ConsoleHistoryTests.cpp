#include "Panels/ConsoleHistory.h"

#include <gtest/gtest.h>

namespace Durin::MainFrame
{
	TEST(FConsoleHistoryTests, MixedRowsKeepTheirIdsThroughEvictionAndClear)
	{
		FConsoleHistory History;
		History.AddText(EConsoleRecordType::Command, "> help");
		FLogRecord Log("Editor");
		Log.Message = "Ready";
		History.AddLogs({{Log}});
		const auto& Rows = History.GetRecords();
		const auto LogId = Rows.back().Id;
		for (size_t I = 0; I < FConsoleHistory::MaxRecords - 1; ++I)
			History.AddText(EConsoleRecordType::Result, "Output");

		ASSERT_EQ(Rows.size(), FConsoleHistory::MaxRecords);
		EXPECT_EQ(Rows.front().Id, LogId);
		EXPECT_EQ(Rows.front().Log.Message, "Ready");
		const auto LastId = Rows.back().Id;
		History.Clear();
		ASSERT_TRUE(Rows.empty());
		History.AddText(EConsoleRecordType::Command, "> clear");
		EXPECT_GT(Rows.front().Id, LastId);
	}

	TEST(FConsoleHistoryTests, OnlyImportantLogsAccumulateUntilReadOrCleared)
	{
		FConsoleHistory History;
		History.AddText(EConsoleRecordType::Warning, "Skipped records");
		History.AddText(EConsoleRecordType::Error, "Command failed");
		EXPECT_EQ(History.GetRecords().front().Issue(), EConsoleIssue::Warning);
		EXPECT_EQ(History.GetRecords().back().Issue(), EConsoleIssue::Error);
		EXPECT_EQ(History.GetUnreadCount(), 0u);

		for (const auto Level : {ELogLevel::Info, ELogLevel::Warn, ELogLevel::Error, ELogLevel::Fatal})
		{
			FLogRecord Log("Engine");
			Log.Level = Level;
			History.AddLogs({{Log}});
		}
		EXPECT_EQ(History.GetUnreadCount(), 3u);
		History.MarkRead();
		EXPECT_EQ(History.GetUnreadCount(), 0u);
		EXPECT_EQ(History.GetRecords().back().Issue(), EConsoleIssue::Error);

		FLogRecord Warning("Editor");
		Warning.Level = ELogLevel::Warn;
		History.AddLogs({{Warning}});
		ASSERT_EQ(History.GetUnreadCount(), 1u);
		History.Clear();
		EXPECT_EQ(History.GetUnreadCount(), 0u);
	}

	TEST(FConsoleHistoryTests, MultilineOutputPreservesIndentationAndEmptyLines)
	{
		FConsoleHistory History;
		History.AddText(EConsoleRecordType::Result, "Commands:\r\n\n  help\n");
		const auto& Rows = History.GetRecords();
		ASSERT_EQ(Rows.size(), 3u);
		EXPECT_EQ(Rows[0].Text, "Commands:");
		EXPECT_TRUE(Rows[1].Text.empty());
		EXPECT_EQ(Rows[2].Text, "  help");
		EXPECT_EQ(Rows[2].Type, EConsoleRecordType::Result);
	}
}
