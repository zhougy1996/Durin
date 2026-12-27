#include "Panels/ConsoleRecordModel.h"

#include <gtest/gtest.h>

TEST(FConsoleRecordModelTests, BoundsCombinedLogAndCommandRecords)
{
	Durin::MainFrame::FConsoleRecordModel Model;
	for (size_t Index = 0; Index < Durin::MainFrame::FConsoleRecordModel::MaxRecords; ++Index)
	{
		Durin::FLogRecord Record;
		Record.Sequence = Index + 1;
		Record.Level = Durin::ELogLevel::Info;
		Record.Message = std::format("Log {}", Index);
		Model.AddLog(std::move(Record));
	}
	Model.AddText(Durin::MainFrame::EConsoleRecordType::Command, "> help");
	Model.AddText(Durin::MainFrame::EConsoleRecordType::Result, "Available commands");

	const std::deque<Durin::MainFrame::FConsoleRecord>& Records = Model.GetRecords();
	ASSERT_EQ(Records.size(), Durin::MainFrame::FConsoleRecordModel::MaxRecords);
	EXPECT_EQ(Records.front().Log.Sequence, 3u);
	EXPECT_EQ(Records[Records.size() - 2].Type, Durin::MainFrame::EConsoleRecordType::Command);
	EXPECT_EQ(Records.back().Type, Durin::MainFrame::EConsoleRecordType::Result);
}

TEST(FConsoleRecordModelTests, RepresentsHistoryGapsAndFatalLogs)
{
	Durin::MainFrame::FConsoleRecordModel Model;
	Durin::FLogRecord FatalRecord;
	FatalRecord.Sequence = 38;
	FatalRecord.Level = Durin::ELogLevel::Fatal;
	FatalRecord.Module = "Engine";
	FatalRecord.CategoryOverride = "Runtime";
	FatalRecord.Message = "Fatal failure";
	Model.AddLog(std::move(FatalRecord));
	Model.SetHistoryGap(37);

	const std::deque<Durin::MainFrame::FConsoleRecord>& Records = Model.GetRecords();
	ASSERT_EQ(Records.size(), 2u);
	EXPECT_EQ(Records.front().Type, Durin::MainFrame::EConsoleRecordType::Log);
	EXPECT_EQ(Records.front().Log.Level, Durin::ELogLevel::Fatal);
	EXPECT_EQ(Records.front().Issue(), Durin::MainFrame::EConsoleIssue::Error);
	EXPECT_EQ(Records.back().Issue(), Durin::MainFrame::EConsoleIssue::Warning);
	EXPECT_EQ(Records.front().Log.Module, "Engine");
	EXPECT_EQ(Records.front().Log.CategoryOverride, "Runtime");
	EXPECT_EQ(Records.front().Log.GetCategory(), "Runtime");
	EXPECT_EQ(Records.back().Type, Durin::MainFrame::EConsoleRecordType::HistoryGap);
	EXPECT_NE(Records.back().Text.find("37"), std::string::npos);
	EXPECT_EQ(Durin::MainFrame::FConsoleRecordModel::LogLevelCount, 6u);
}

TEST(FConsoleRecordModelTests, SplitsMultilineTextIntoSingleLineRecords)
{
	Durin::MainFrame::FConsoleRecordModel Model;
	Model.AddText(Durin::MainFrame::EConsoleRecordType::Result, "Available commands:\r\n  help\n  pie.play");

	const std::deque<Durin::MainFrame::FConsoleRecord>& Records = Model.GetRecords();
	ASSERT_EQ(Records.size(), 3u);
	EXPECT_EQ(Records[0].Type, Durin::MainFrame::EConsoleRecordType::Result);
	EXPECT_EQ(Records[0].Text, "Available commands:");
	EXPECT_EQ(Records[1].Text, "  help");
	EXPECT_EQ(Records[2].Text, "  pie.play");
}

TEST(FConsoleRecordModelTests, KeepsHistoryGapVisibleAtCapacity)
{
	Durin::MainFrame::FConsoleRecordModel Model;
	Model.SetHistoryGap(9);
	for (size_t Index = 0; Index < Durin::MainFrame::FConsoleRecordModel::MaxRecords; ++Index)
	{
		Durin::FLogRecord Record;
		Record.Sequence = Index + 10;
		Model.AddLog(std::move(Record));
	}
	Model.SetHistoryGap(9);

	const std::deque<Durin::MainFrame::FConsoleRecord>& Records = Model.GetRecords();
	ASSERT_EQ(Records.size(), Durin::MainFrame::FConsoleRecordModel::MaxRecords);
	EXPECT_EQ(Records.front().Log.Sequence, 11u);
	EXPECT_EQ(Records.back().Type, Durin::MainFrame::EConsoleRecordType::HistoryGap);
}

TEST(FConsoleRecordModelTests, BurstFiltersRetainedLogsAndKeepsManualScroll)
{
	using namespace Durin;
	using namespace Durin::MainFrame;
	FConsoleRecordModel Model;
	for (size_t I = 1; I <= 6000; ++I)
	{
		FLogRecord Log;
		Log.Sequence = I;
		Log.Level = I % 10 == 0 ? ELogLevel::Error : ELogLevel::Info;
		Log.Module = "Editor";
		Log.CategoryOverride = "Preview";
		Log.Message = "Missing texture";
		Model.AddLog(std::move(Log));
	}
	const auto& Rows = Model.GetRecords();
	ASSERT_EQ(Rows.size(), 5000u);
	EXPECT_EQ(Rows.front().Log.Sequence, 1001u);
	EXPECT_EQ(std::ranges::count_if(Rows, [](const auto& Row) {
		return Row.Matches(ELogLevel::Error, "TEXTURE");
	}), 500);
	EXPECT_TRUE(Rows.front().Matches(ELogLevel::Info, "editor"));
	EXPECT_TRUE(Rows.front().Matches(ELogLevel::Info, "preVIEW"));
	EXPECT_FALSE(Rows.front().Matches(ELogLevel::Info, "mesh"));
	Model.AddText(EConsoleRecordType::Result, "Completed");
	EXPECT_TRUE(Rows.back().Matches(ELogLevel::Fatal, "complete"));
	EXPECT_FALSE(Rows.back().Matches(ELogLevel::Trace, "texture"));
	EXPECT_TRUE(ShouldFollowConsole(98, 100, true, true));
	EXPECT_FALSE(ShouldFollowConsole(97, 100, true, true));
	EXPECT_FALSE(ShouldFollowConsole(100, 100, false, true));
	EXPECT_FALSE(ShouldFollowConsole(100, 100, true, false));
}
