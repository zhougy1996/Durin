#include "Logging/Logger.h"
#include "Logging/LogConfig.h"
#include "Logging/LogDispatchQueue.h"
#include "Diagnostics/ProcessCrashContext.h"
#include "Misc/FilePath.h"
#include "LogTestSupport.h"
#include "NativeTestSupport.h"
#include "Yaml/Yaml.h"

#include <gtest/gtest.h>

#include <barrier>

namespace
{
	struct FLogFormatProbe
	{
		int& Calls;
	};
}

template<>
struct std::formatter<FLogFormatProbe> : std::formatter<int>
{
	auto format(const FLogFormatProbe& Probe, std::format_context& Context) const
	{
		return std::formatter<int>::format(++Probe.Calls, Context);
	}
};

namespace
{
	auto MakeTestDirectory(std::string_view Suffix) -> std::filesystem::path
	{
		const std::filesystem::path Directory = Durin::Testing::GetTestWorkDirectory() / "LoggerTests" / Suffix;
		std::error_code Error;
		Durin::Testing::RemoveTestWorkDirectory(Directory, Error);
		std::filesystem::create_directories(Directory);
		return Directory;
	}

	auto MakeSettings(const std::filesystem::path& Directory, uint32_t PendingLogCapacity = 0) -> Durin::FLogSettings
	{
		Durin::FLogSettings Settings;
		Settings.ConsoleLevel = Durin::ELogLevel::Fatal;
		Settings.FileLevel = Durin::ELogLevel::Trace;
		Settings.PendingLogCapacity = PendingLogCapacity;
		Settings.LogDirectory = Directory;
		Settings.RuntimeVariant = "CoreTests";
		Settings.FlushIntervalMilliseconds = 50;
		return Settings;
	}

	auto FindLogFiles(const std::filesystem::path& Directory) -> std::vector<std::filesystem::path>
	{
		std::vector<std::filesystem::path> Files;
		for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(Directory))
		{
			if (Entry.is_regular_file() && Entry.path().extension() == ".log") Files.push_back(Entry.path());
		}
		return Files;
	}

	auto ReadFile(const std::filesystem::path& Path) -> std::string
	{
		std::ifstream Stream(Path, std::ios::binary);
		return {std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
	}
}

TEST(FLoggerTests, SkipsFormattingWhenNoOutputNeedsTheRecord)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("NoConsumer");
	auto Settings = MakeSettings(Directory);
	Settings.FileLevel = ELogLevel::Warn;
	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(Settings));
	int Calls = 0;
	Logger.Log(ELogLevel::Info, std::source_location::current(), "Source", "Ignored {}", FLogFormatProbe{Calls});
	EXPECT_EQ(Calls, 0);
	Logger.Log(ELogLevel::Warn, std::source_location::current(), "Source", "Visible {}", FLogFormatProbe{Calls});
	EXPECT_EQ(Calls, 1);
	Logger.Shutdown();
	const auto Files = FindLogFiles(Directory);
	ASSERT_EQ(Files.size(), 1u);
	EXPECT_TRUE(ReadFile(Files.front()).contains("Visible 1"));

	Logger.Log(ELogLevel::Info, std::source_location::current(), "Source", "Fallback {}", FLogFormatProbe{Calls});
	EXPECT_EQ(Calls, 2);
}

TEST(FLoggerTests, PublishesCrashReadablePathAndAuthoritativeSequences)
{
	Durin::FLogger Logger;
	const std::filesystem::path Directory = MakeTestDirectory("CrashSnapshot");
	ASSERT_TRUE(Logger.Initialize(MakeSettings(Directory)));
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "accepted record");
	const auto Snapshot = Durin::ReadProcessCrashContext();
	EXPECT_EQ(Durin::FilePathFromUtf8(Snapshot.ActiveLogPath.data()).parent_path(), Directory);
	EXPECT_GE(Snapshot.LastAcceptedLogSequence, 1u);
	Logger.Shutdown();
	EXPECT_EQ(Durin::ReadProcessCrashContext().LastProcessedLogSequence, Snapshot.LastAcceptedLogSequence);
}

TEST(FLoggerTests, DrainsPendingRecordsOnceAndReportsOverflow)
{
	using namespace Durin;
	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(MakeSettings(MakeTestDirectory("Pending"), 2)));
	for (int Index = 1; Index <= 3; ++Index)
		Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "Message {}", Index);
	ASSERT_TRUE(Testing::WaitForLogDispatch());
	const auto Batch = Logger.DrainPendingLogs();
	EXPECT_EQ(Batch.Skipped, 1u);
	ASSERT_EQ(Batch.Records.size(), 2u);
	EXPECT_EQ(Batch.Records.front().Message, "Message 2");
	EXPECT_EQ(Batch.Records.back().Message, "Message 3");
	const auto Empty = Logger.DrainPendingLogs();
	EXPECT_TRUE(Empty.Records.empty());
	EXPECT_EQ(Empty.Skipped, 0u);

	Logger.Log(ELogLevel::Warn, std::source_location::current(), "LoggerTests", "Next");
	ASSERT_TRUE(Testing::WaitForLogDispatch());
	const auto Next = Logger.DrainPendingLogs();
	Logger.Shutdown();
	ASSERT_EQ(Next.Records.size(), 1u);
	EXPECT_EQ(Next.Records.front().Message, "Next");
	EXPECT_EQ(Next.Records.front().Module, "LoggerTests");
	EXPECT_EQ(Next.Records.front().Level, ELogLevel::Warn);
}

TEST(FLoggerTests, FatalReportsBeforeInitializationAndLeavesExitToTheCaller)
{
	EXPECT_EXIT({
		Durin::FLogger Logger;
		Logger.Log(Durin::ELogLevel::Fatal, std::source_location::current(), "LoggerTests", "Direct {}", 23);
		std::_Exit(17);
	}, testing::ExitedWithCode(17), "Direct 23");
}

TEST(FLoggerTests, ShutdownClosesLogFilesBeforeLoggerDestruction)
{
	const std::filesystem::path Directory = MakeTestDirectory("ClosedOnShutdown");
	Durin::FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(MakeSettings(Directory)));
	Logger.Log(Durin::ELogLevel::Error, std::source_location::current(), "LoggerTests", "Persist before shutdown");
	Logger.Shutdown();
	const auto Files = FindLogFiles(Directory);
	ASSERT_EQ(Files.size(), 1u);
	EXPECT_NE(ReadFile(Files.front()).find("Persist before shutdown"), std::string::npos);
	std::error_code Error;
	Durin::Testing::RemoveTestWorkDirectory(Directory, Error);
	EXPECT_FALSE(Error) << Error.message();
	EXPECT_FALSE(std::filesystem::exists(Directory));
}

TEST(FLoggerTests, ShutdownCompletesWithConcurrentErrorProducers)
{
	Durin::FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(MakeSettings(MakeTestDirectory("ErrorShutdown"))));
	constexpr int ProducerCount = 8;
	std::barrier Start(ProducerCount + 1);
	std::vector<std::future<void>> Producers;
	for (int ProducerIndex = 0; ProducerIndex < ProducerCount; ++ProducerIndex)
	{
		Producers.push_back(std::async(std::launch::async, [&Logger, &Start, ProducerIndex] {
			Start.arrive_and_wait();
			Logger.Log(Durin::ELogLevel::Error, std::source_location::current(), "LoggerTests",
				"Error during shutdown {}", ProducerIndex);
		}));
	}
	Start.arrive_and_wait();
	Logger.Shutdown();
	for (std::future<void>& Producer : Producers)
	{
		EXPECT_EQ(Producer.wait_for(std::chrono::seconds(2)), std::future_status::ready);
	}
}

TEST(FLogDispatchQueueTests, FullQueueDropsOrdinaryLogsAndReturnsErrorsForFallback)
{
	using namespace Durin;
	Private::FLogDispatchQueue Queue([](uint64) {});
	Queue.Open(1);
	ASSERT_TRUE(Queue.Submit(FLogRecord("First")));
	for (const auto Level : {ELogLevel::Trace, ELogLevel::Debug, ELogLevel::Info, ELogLevel::Warn})
	{
		FLogRecord Record("Overflow");
		Record.Level = Level;
		EXPECT_TRUE(Queue.Submit(std::move(Record)));
	}
	FLogRecord Error("Core");
	Error.Level = ELogLevel::Error;
	Error.Message = "Still available";
	EXPECT_FALSE(Queue.Submit(std::move(Error)));
	EXPECT_EQ(Error.Message, "Still available");
	EXPECT_EQ(Queue.TakeDroppedCount(), 4u);
	EXPECT_EQ(Queue.TakeDroppedCount(), 0u);
}

TEST(FLoggerTests, ShutdownDiscardsUnreadLogs)
{
	Durin::FLogger Logger;
	const auto Settings = MakeSettings(MakeTestDirectory("PendingShutdown"), 1);
	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "Before shutdown");
	Logger.Shutdown();
	ASSERT_TRUE(Logger.Initialize(Settings));
	EXPECT_TRUE(Logger.DrainPendingLogs().Records.empty());
}

TEST(FLoggerTests, RotatesBetweenRecordsAndPublishesTheActiveUnicodePath)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("Rotation") / u8"鏃ュ織";
	auto Settings = MakeSettings(Directory);
	Settings.MaxFileSizeBytes = 1024;
	Settings.MaxFilesPerSession = 2;
	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(Settings));
	const auto Active = [] {
		return FilePathFromUtf8(ReadProcessCrashContext().ActiveLogPath.data());
	};
	const auto First = Active();
	EXPECT_EQ(First.parent_path(), Directory);
	const std::string Payload(1200, 'x');
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "{}", Payload);
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "Second");
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "Third {}", Payload);
	Logger.Shutdown();
	EXPECT_TRUE(Active().empty());
	EXPECT_FALSE(std::filesystem::exists(First));
	auto Files = FindLogFiles(Directory);
	ASSERT_EQ(Files.size(), 2u);
	std::ranges::sort(Files);
	EXPECT_TRUE(ReadFile(Files[0]).contains("Second"));
	EXPECT_TRUE(ReadFile(Files[1]).contains("Third " + Payload));
}

TEST(FLoggerTests, RetentionPreservesLiveSessionsAndUnrelatedNeighbors)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("Retention");
	auto Settings = MakeSettings(Directory);
	Settings.MaxSessions = 1;
	const auto Neighbor = Directory / "Durin-CoreTests-20200101-000000-1.log";
	std::ofstream(Neighbor) << "unrelated";
	const auto Link = Directory / "Durin-CoreTests-00000000000000000001-0000000001.00000000000000000000.log";
	std::error_code Error;
	std::filesystem::create_symlink(Neighbor, Link, Error);

	FLogger First, Second;
	ASSERT_TRUE(First.Initialize(Settings));
	const auto One = FilePathFromUtf8(ReadProcessCrashContext().ActiveLogPath.data());
	ASSERT_TRUE(Second.Initialize(Settings));
	const auto Two = FilePathFromUtf8(ReadProcessCrashContext().ActiveLogPath.data());
	EXPECT_NE(One, Two);
	EXPECT_TRUE(std::filesystem::exists(One));
	Second.Shutdown();
	ASSERT_TRUE(Second.Initialize(Settings));
	EXPECT_FALSE(std::filesystem::exists(Two));
	EXPECT_TRUE(std::filesystem::exists(One));
	EXPECT_EQ(ReadFile(Neighbor), "unrelated");
	if (!Error) EXPECT_TRUE(std::filesystem::is_symlink(Link));
}

TEST(FLoggerTests, FailedRotationPreservesPendingLogs)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("FailedRotation");
	auto Settings = MakeSettings(Directory, 8);
	Settings.MaxFileSizeBytes = 1024;
	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "{}", std::string(1200, 'x'));
	const auto First = FilePathFromUtf8(ReadProcessCrashContext().ActiveLogPath.data());
	auto Blocked = First.stem();
	Blocked.replace_extension(".00000000000000000001.log");
	const auto Neighbor = Directory / Blocked;
	std::ofstream(Neighbor) << "occupied";
	Logger.Log(ELogLevel::Warn, std::source_location::current(), "LoggerTests", "After rotation");
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "Still delivered");
	ASSERT_TRUE(Testing::WaitForLogDispatch());
	EXPECT_EQ(ReadFile(Neighbor), "occupied");
	EXPECT_EQ(ReadProcessCrashContext().ActiveLogPath[0], '\0');
	EXPECT_EQ(Logger.DrainPendingLogs().Records.size(), 3u);
	Logger.Shutdown();
	ASSERT_TRUE(Logger.Initialize(Settings));
	EXPECT_NE(ReadProcessCrashContext().ActiveLogPath[0], '\0');
}

TEST(FLoggerTests, RedirectedConsoleWritesPlainModuleAndMessage)
{
	EXPECT_EXIT({
		Durin::FLogger Logger;
		auto Settings = MakeSettings(MakeTestDirectory("Redirected"));
		Settings.Console = Durin::ELogConsole::Stderr;
		Settings.ConsoleLevel = Durin::ELogLevel::Warn;
		if (!Logger.Initialize(Settings)) std::_Exit(1);
		Logger.Log(Durin::ELogLevel::Warn, std::source_location::current(), "Engine", "[GC] Trigger");
		Logger.Shutdown();
		std::_Exit(0);
	}, testing::ExitedWithCode(0), "^\\[..:..:..\\]\\[Warn\\]\\[Engine\\] \\[GC\\] Trigger\n$");
}

TEST(FLoggerTests, FileInitializationFailureFallsBackWithoutFailingLogger)
{
	const std::filesystem::path Directory = MakeTestDirectory("Fallback");
	const std::filesystem::path NotDirectory = Directory / "file";
	std::ofstream(NotDirectory) << "not a directory";
	Durin::FLogger Logger;
	Durin::FLogSettings Settings = MakeSettings(NotDirectory);
	Settings.ConsoleLevel = Durin::ELogLevel::Error;
	ASSERT_TRUE(Logger.Initialize(Settings));
	int Calls = 0;
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "File only {}", FLogFormatProbe{Calls});
	EXPECT_EQ(Calls, 0);
	Logger.Log(Durin::ELogLevel::Error, std::source_location::current(), "LoggerTests", "Fallback remains alive");
	Logger.Shutdown();
}

TEST(FLoggerTests, ConfiguredThresholdsDoNotFilterPendingLogs)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("ConfiguredLevels");
	auto Settings = MakeSettings(Directory, 2);
	FYamlDocument Config;
	ASSERT_TRUE(Config.Parse("ConsoleLevel: CRITICAL\nFileLevel: Warning\nMaxFileSizeMiB: 2\n"));
	ASSERT_TRUE(Private::ApplyLogConfig(Config.GetRootView(), Settings).empty());
	EXPECT_EQ(Settings.ConsoleLevel, ELogLevel::Fatal);
	EXPECT_EQ(Settings.FileLevel, ELogLevel::Warn);
	EXPECT_EQ(Settings.MaxFileSizeBytes, 2ull * 1024 * 1024);

	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Log(ELogLevel::Info, std::source_location::current(), "Source", "Consumer only");
	Logger.Log(ELogLevel::Warn, std::source_location::current(), "Source", "At threshold");
	ASSERT_TRUE(Durin::Testing::WaitForLogDispatch());
	const auto Batch = Logger.DrainPendingLogs();
	Logger.Shutdown();
	ASSERT_EQ(Batch.Records.size(), 2u);
	EXPECT_EQ(Batch.Records[0].Message, "Consumer only");
	const auto Files = FindLogFiles(Directory);
	ASSERT_EQ(Files.size(), 1u);
	const auto Text = ReadFile(Files.front());
	EXPECT_FALSE(Text.contains("Consumer only"));
	EXPECT_TRUE(Text.contains("At threshold"));
}

TEST(FLoggerTests, InvalidConfigPreservesHostDefaultsWithoutWrapping)
{
	using namespace Durin;
	FLogSettings Settings;
	Settings.ConsoleLevel = ELogLevel::Info;
	const auto Defaults = Settings;
	FYamlDocument Config;
	ASSERT_TRUE(Config.Parse("ConsoleLevel: invalid\nFileLevel: DeBuG\nQueueCapacity: 4294967296\n"
		"MaxFileSizeMiB: 18446744073709551615\nMaxSessions: -1\n"));
	const auto Warnings = Private::ApplyLogConfig(Config.GetRootView(), Settings);
	for (const auto Key : {"ConsoleLevel", "QueueCapacity", "MaxFileSizeMiB", "MaxSessions"})
		EXPECT_TRUE(std::ranges::any_of(Warnings, [Key](const auto& Warning) { return Warning.contains(Key); }));
	EXPECT_EQ(Settings.ConsoleLevel, Defaults.ConsoleLevel);
	EXPECT_EQ(Settings.FileLevel, ELogLevel::Debug);
	EXPECT_EQ(Settings.QueueCapacity, Defaults.QueueCapacity);
	EXPECT_EQ(Settings.MaxFileSizeBytes, Defaults.MaxFileSizeBytes);
	EXPECT_EQ(Settings.MaxSessions, Defaults.MaxSessions);
}
