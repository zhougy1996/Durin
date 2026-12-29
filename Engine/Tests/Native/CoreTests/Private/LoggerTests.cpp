#include "Logging/Logger.h"
#include "Logging/LogConfig.h"
#include "Logging/LogDispatchQueue.h"
#include "Diagnostics/ProcessCrashContext.h"
#include "Misc/FilePath.h"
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

	auto MakeSettings(const std::filesystem::path& Directory, uint32_t HistoryCapacity = 0) -> Durin::FLogSettings
	{
		Durin::FLogSettings Settings;
		Settings.ConsoleLevel = Durin::ELogLevel::Fatal;
		Settings.FileLevel = Durin::ELogLevel::Trace;
		Settings.HistoryCapacity = HistoryCapacity;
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

TEST(FLoggerTests, DisabledHistorySkipsFormattingUntilAnOutputNeedsTheRecord)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("NoHistory");
	auto Settings = MakeSettings(Directory);
	EXPECT_EQ(FLogSettings{}.HistoryCapacity, 0u);
	FYamlDocument Config;
	ASSERT_TRUE(Config.Parse("HistoryCapacity: 5000\nFileLevel: Warn\n"));
	ASSERT_TRUE(Private::ApplyLogConfig(Config.GetRootView(), ELogHistory::Disabled, Settings).empty());
	EXPECT_EQ(Settings.HistoryCapacity, 0u);

	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(Settings));
	int Calls = 0;
	Logger.Log(ELogLevel::Info, std::source_location::current(), "Source", "Ignored {}", FLogFormatProbe{Calls});
	EXPECT_EQ(Calls, 0);
	Logger.Log(ELogLevel::Warn, std::source_location::current(), "Source", "Visible {}", FLogFormatProbe{Calls});
	Logger.Flush();
	EXPECT_EQ(Calls, 1);
	const auto Read = Logger.ReadRecords(37);
	EXPECT_TRUE(Read.Records.empty());
	EXPECT_EQ(Read.NewestAvailableSequence, 0u);
	EXPECT_EQ(Read.NextSequence, 37u);
	const auto Files = FindLogFiles(Directory);
	ASSERT_EQ(Files.size(), 1u);
	EXPECT_TRUE(ReadFile(Files.front()).contains("Visible 1"));

	Logger.Shutdown();
	Logger.Log(ELogLevel::Info, std::source_location::current(), "Source", "Fallback {}", FLogFormatProbe{Calls});
	EXPECT_EQ(Calls, 2);
}

TEST(FLoggerTests, EmptyHistoryPreservesTheRequestedCursor)
{
	Durin::FLogger Logger;
	const Durin::FLogReadResult Read = Logger.ReadRecords(37, 0);
	EXPECT_TRUE(Read.Records.empty());
	EXPECT_EQ(Read.OldestAvailableSequence, 0u);
	EXPECT_EQ(Read.NewestAvailableSequence, 0u);
	EXPECT_EQ(Read.NextSequence, 37u);
	EXPECT_EQ(Read.EvictedRecordCount, 0u);
}

TEST(FLoggerTests, PublishesCrashReadablePathAndAuthoritativeSequences)
{
	Durin::FLogger Logger;
	const std::filesystem::path Directory = MakeTestDirectory("CrashSnapshot");
	ASSERT_TRUE(Logger.Initialize(MakeSettings(Directory)));
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "accepted record");
	Logger.Flush();
	const auto Snapshot = Durin::ReadProcessCrashContext();
	EXPECT_EQ(Durin::FilePathFromUtf8(Snapshot.ActiveLogPath.data()).parent_path(), Directory);
	EXPECT_GE(Snapshot.LastAcceptedLogSequence, 1u);
	EXPECT_EQ(Snapshot.LastProcessedLogSequence, Snapshot.LastAcceptedLogSequence);
	Logger.Shutdown();
}

TEST(FLoggerTests, ReadsHistoryInBoundedBatches)
{
	Durin::FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(MakeSettings(MakeTestDirectory("HistoryBatches"), 512)));
	for (int Index = 0; Index < 25; ++Index)
	{
		Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "Batch {}", Index);
	}
	Logger.Flush();

	uint64_t Cursor = 1;
	std::vector<Durin::FLogRecord> Records;
	for (int BatchIndex = 0; BatchIndex < 4; ++BatchIndex)
	{
		Durin::FLogReadResult Read = Logger.ReadRecords(Cursor, 7);
		EXPECT_LE(Read.Records.size(), 7u);
		Cursor = Read.NextSequence;
		Records.insert(Records.end(), Read.Records.begin(), Read.Records.end());
	}
	ASSERT_EQ(Records.size(), 25u);
	EXPECT_EQ(Cursor, Records.back().Sequence + 1);
	EXPECT_TRUE(Logger.ReadRecords(Cursor, 7).Records.empty());
}

TEST(FLoggerTests, ReportsHistoryEvictionGaps)
{
	Durin::FLogger Logger;
	const auto Settings = MakeSettings(MakeTestDirectory("HistoryEviction"), 256);
	ASSERT_TRUE(Logger.Initialize(Settings));
	for (int Index = 0; Index < 300; ++Index)
	{
		Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "Evict {}", Index);
	}
	Logger.Flush();

	const Durin::FLogReadResult Read = Logger.ReadRecords(1, 4096);
	ASSERT_EQ(Read.Records.size(), 256u);
	EXPECT_EQ(Read.OldestAvailableSequence, 45u);
	EXPECT_EQ(Read.NewestAvailableSequence, 300u);
	EXPECT_EQ(Read.EvictedRecordCount, 44u);
	EXPECT_EQ(Read.NextSequence, 301u);
}

TEST(FLoggerTests, PreservesOrderedHistoryDuringConcurrentProductionAndReads)
{
	Durin::FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(MakeSettings(MakeTestDirectory("ConcurrentHistory"), 512)));
	std::atomic<bool> bStopReader = false;
	auto Reader = std::async(std::launch::async, [&] {
		std::vector<uint64_t> Sequences;
		uint64_t Cursor = 1;
		while (!bStopReader.load(std::memory_order_acquire))
		{
			Durin::FLogReadResult Read = Logger.ReadRecords(Cursor, 17);
			Cursor = Read.NextSequence;
			for (const Durin::FLogRecord& Record : Read.Records) Sequences.push_back(Record.Sequence);
			if (Read.Records.empty()) std::this_thread::yield();
		}
		for (;;)
		{
			Durin::FLogReadResult Read = Logger.ReadRecords(Cursor, 17);
			if (Read.Records.empty()) break;
			Cursor = Read.NextSequence;
			for (const Durin::FLogRecord& Record : Read.Records) Sequences.push_back(Record.Sequence);
		}
		return Sequences;
	});

	std::vector<std::thread> Producers;
	for (int ThreadIndex = 0; ThreadIndex < 4; ++ThreadIndex)
	{
		Producers.emplace_back([&Logger, ThreadIndex] {
			for (int MessageIndex = 0; MessageIndex < 100; ++MessageIndex)
			{
				Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "{}:{}", ThreadIndex, MessageIndex);
			}
		});
	}
	for (std::thread& Producer : Producers) Producer.join();
	Logger.Flush();
	bStopReader.store(true, std::memory_order_release);
	const std::vector<uint64_t> Sequences = Reader.get();

	ASSERT_EQ(Sequences.size(), 400u);
	EXPECT_TRUE(std::ranges::is_sorted(Sequences));
	EXPECT_EQ(std::unordered_set<uint64_t>(Sequences.begin(), Sequences.end()).size(), Sequences.size());
}

TEST(FLoggerTests, RetainsOwnedStructuredRecords)
{
	Durin::FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(MakeSettings(MakeTestDirectory("Structured"), 512)));

	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "Value {}", 42);
	Logger.Flush();

	const Durin::FLogReadResult Read = Logger.ReadRecords(1);
	Logger.Shutdown();
	ASSERT_EQ(Read.Records.size(), 1u);
	const Durin::FLogRecord& Record = Read.Records.front();
	EXPECT_GT(Record.Sequence, 0u);
	EXPECT_EQ(Record.Level, Durin::ELogLevel::Info);
	EXPECT_EQ(Record.Module, "LoggerTests");
	EXPECT_EQ(Record.Message, "Value 42");
	EXPECT_FALSE(Record.ThreadName.empty());
	EXPECT_GT(Record.ThreadId, 0u);
	EXPECT_FALSE(Record.File.empty());
	EXPECT_GT(Record.Line, 0u);
	EXPECT_FALSE(Record.Function.empty());
}

TEST(FLoggerTests, ExplicitFlushIncludesEarlierErrors)
{
	const auto Directory = MakeTestDirectory("FlushPrefix");
	Durin::FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(MakeSettings(Directory)));
	Logger.Flush();
	Logger.Log(Durin::ELogLevel::Error, std::source_location::current(), "LoggerTests", "Before flush {}", 17);
	Logger.Flush();
	const auto Files = FindLogFiles(Directory);
	ASSERT_EQ(Files.size(), 1u);
	EXPECT_TRUE(ReadFile(Files.front()).contains("[LoggerTests] Before flush 17"));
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
	Logger.Flush();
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

namespace
{
	using FQueue = Durin::Private::FLogDispatchQueue;

	auto MakeRecord(Durin::ELogLevel Level) -> Durin::FLogRecord
	{
		Durin::FLogRecord Record("LoggerTests");
		Record.Level = Level;
		return Record;
	}

	auto Take(FQueue& Queue) -> FQueue::FItem
	{
		return Queue.TakeUntil(std::chrono::steady_clock::now());
	}
}

TEST(FLogDispatchQueueTests, ErrorReturnsBeforeConsumptionAndFlushSealsThePrefix)
{
	using namespace Durin;
	FQueue Queue([](uint64) {});
	Queue.Open(2);
	ASSERT_TRUE(Queue.Submit(MakeRecord(ELogLevel::Error)));
	auto First = Queue.RequestFlush();
	ASSERT_TRUE(Queue.Submit(MakeRecord(ELogLevel::Info)));
	auto Second = Queue.RequestFlush();

	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 1u);
	auto Marker = Take(Queue);
	EXPECT_EQ(First.wait_for(std::chrono::seconds(0)), std::future_status::timeout);
	std::get<std::promise<void>>(Marker).set_value();
	EXPECT_EQ(First.wait_for(std::chrono::seconds(0)), std::future_status::ready);
	EXPECT_EQ(Second.wait_for(std::chrono::seconds(0)), std::future_status::timeout);
	ASSERT_TRUE(Queue.Submit(MakeRecord(ELogLevel::Warn)));
	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 2u);
	std::get<std::promise<void>>(Take(Queue)).set_value();
	EXPECT_EQ(Second.wait_for(std::chrono::seconds(0)), std::future_status::ready);
	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 3u);
}

TEST(FLogDispatchQueueTests, FullQueueCoalescesDropsOnBothSidesOfFlushAndDrainsOnClose)
{
	using namespace Durin;
	FQueue Queue([](uint64) {});
	Queue.Open(1);
	ASSERT_TRUE(Queue.Submit(MakeRecord(ELogLevel::Info)));
	EXPECT_FALSE(Queue.Submit(MakeRecord(ELogLevel::Fatal)));
	for (auto Level : {ELogLevel::Trace, ELogLevel::Debug, ELogLevel::Info, ELogLevel::Warn})
		EXPECT_TRUE(Queue.Submit(MakeRecord(Level)));
	auto Done = Queue.RequestFlush();
	Queue.Submit(MakeRecord(ELogLevel::Debug));
	Queue.Close();
	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 1u);
	const auto Before = std::get<FQueue::FDrops>(Take(Queue));
	EXPECT_EQ(Before.Sequence, 2u);
	for (auto Count : Before.Counts) EXPECT_EQ(Count, 1u);
	std::get<std::promise<void>>(Take(Queue)).set_value();
	EXPECT_EQ(Done.wait_for(std::chrono::seconds(0)), std::future_status::ready);
	const auto After = std::get<FQueue::FDrops>(Take(Queue));
	EXPECT_EQ(After.Sequence, 3u);
	EXPECT_EQ(After.Counts[1], 1u);
	EXPECT_EQ(std::get<FQueue::EStop>(Take(Queue)), FQueue::EStop::Closed);
}

TEST(FLogDispatchQueueTests, RecoveryOrdersSummaryBeforeWaitingError)
{
	using namespace Durin;
	FQueue Queue([](uint64) {});
	Queue.Open(1);
	Queue.Submit(MakeRecord(ELogLevel::Info));
	Queue.Submit(MakeRecord(ELogLevel::Trace));
	std::barrier Start(2);
	auto Producer = std::async(std::launch::async, [&] {
		Start.arrive_and_wait();
		return Queue.Submit(MakeRecord(ELogLevel::Error));
	});
	Start.arrive_and_wait();
	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 1u);
	EXPECT_TRUE(Producer.get());
	EXPECT_EQ(std::get<FQueue::FDrops>(Take(Queue)).Sequence, 2u);
	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 3u);
}

TEST(FLogDispatchQueueTests, CloseRejectsErrorWithoutConsumingItAndRestartResetsSequences)
{
	using namespace Durin;
	FQueue Queue([](uint64) {});
	Queue.Open(1);
	Queue.Submit(MakeRecord(ELogLevel::Info));
	auto Error = MakeRecord(ELogLevel::Error);
	Error.Message = "Keep for fallback";
	std::barrier Start(2);
	auto Producer = std::async(std::launch::async, [&] {
		Start.arrive_and_wait();
		return Queue.Submit(std::move(Error));
	});
	Start.arrive_and_wait();
	Queue.Close();
	EXPECT_FALSE(Producer.get());
	EXPECT_EQ(Error.Message, "Keep for fallback");
	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 1u);
	EXPECT_EQ(std::get<FQueue::EStop>(Take(Queue)), FQueue::EStop::Closed);
	Queue.Open(1);
	ASSERT_TRUE(Queue.Submit(MakeRecord(ELogLevel::Error)));
	EXPECT_EQ(std::get<FLogRecord>(Take(Queue)).Sequence, 1u);
}

TEST(FLoggerTests, OnlyRetainsRecordsFromTheCurrentSession)
{
	Durin::FLogger Logger;
	const Durin::FLogSettings Settings = MakeSettings(MakeTestDirectory("HistoryLifecycle"), 512);
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "Before initialize");
	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "First session");
	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Flush();
	const auto First = Logger.ReadRecords(1);
	ASSERT_EQ(First.Records.size(), 1u);
	EXPECT_EQ(First.Records.front().Sequence, 1u);
	EXPECT_EQ(First.Records.front().Message, "First session");
	Logger.Shutdown();
	Logger.Shutdown();
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "After shutdown");
	EXPECT_TRUE(Logger.ReadRecords(1).Records.empty());

	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Log(Durin::ELogLevel::Info, std::source_location::current(), "LoggerTests", "Second session");
	Logger.Flush();
	const Durin::FLogReadResult Read = Logger.ReadRecords(1);
	ASSERT_EQ(Read.Records.size(), 1u);
	EXPECT_EQ(Read.Records.front().Sequence, 1u);
	EXPECT_EQ(Read.Records.front().Message, "Second session");
}

TEST(FLoggerTests, RotatesBetweenRecordsAndPublishesTheActiveUnicodePath)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("Rotation") / u8"日志";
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
	Logger.Flush();
	EXPECT_EQ(Active(), First);
	EXPECT_TRUE(ReadFile(First).contains(Payload));
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "Second");
	Logger.Flush();
	const auto Second = Active();
	EXPECT_NE(Second, First);
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "Third {}", Payload);
	Logger.Flush();
	EXPECT_FALSE(std::filesystem::exists(First));
	EXPECT_TRUE(ReadFile(Second).contains("Second"));
	EXPECT_TRUE(ReadFile(Active()).contains("Third"));
	EXPECT_EQ(FindLogFiles(Directory).size(), 2u);
	Logger.Shutdown();
	EXPECT_TRUE(Active().empty());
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

TEST(FLoggerTests, FailedRotationReleasesFlushAndPreservesHistory)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("FailedRotation");
	auto Settings = MakeSettings(Directory, 8);
	Settings.MaxFileSizeBytes = 1024;
	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Log(ELogLevel::Info, std::source_location::current(), "LoggerTests", "{}", std::string(1200, 'x'));
	Logger.Flush();
	const auto First = FilePathFromUtf8(ReadProcessCrashContext().ActiveLogPath.data());
	auto Blocked = First.stem();
	Blocked.replace_extension(".00000000000000000001.log");
	const auto Neighbor = Directory / Blocked;
	std::ofstream(Neighbor) << "occupied";
	Logger.Log(ELogLevel::Warn, std::source_location::current(), "LoggerTests", "After rotation");
	Logger.Flush();
	EXPECT_EQ(ReadFile(Neighbor), "occupied");
	EXPECT_EQ(ReadProcessCrashContext().ActiveLogPath[0], '\0');
	EXPECT_EQ(Logger.ReadRecords(1).Records.size(), 2u);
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

TEST(FLoggerTests, ConfiguredThresholdsFilterOutputWithoutFilteringHistory)
{
	using namespace Durin;
	const auto Directory = MakeTestDirectory("ConfiguredLevels");
	auto Settings = MakeSettings(Directory);
	FYamlDocument Config;
	ASSERT_TRUE(Config.Parse("ConsoleLevel: CRITICAL\nFileLevel: Warning\nHistoryCapacity: 2\nMaxFileSizeMiB: 2\n"));
	ASSERT_TRUE(Private::ApplyLogConfig(Config.GetRootView(), ELogHistory::Configured, Settings).empty());
	EXPECT_EQ(Settings.ConsoleLevel, ELogLevel::Fatal);
	EXPECT_EQ(Settings.FileLevel, ELogLevel::Warn);
	EXPECT_EQ(Settings.MaxFileSizeBytes, 2ull * 1024 * 1024);

	FLogger Logger;
	ASSERT_TRUE(Logger.Initialize(Settings));
	Logger.Log(ELogLevel::Info, std::source_location::current(), "Source", "History only");
	Logger.Log(ELogLevel::Warn, std::source_location::current(), "Source", "At threshold");
	Logger.Flush();
	const auto Batch = Logger.ReadRecords(1);
	ASSERT_EQ(Batch.Records.size(), 2u);
	EXPECT_EQ(Batch.Records[0].Message, "History only");
	const auto Files = FindLogFiles(Directory);
	ASSERT_EQ(Files.size(), 1u);
	const auto Text = ReadFile(Files.front());
	EXPECT_FALSE(Text.contains("History only"));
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
	const auto Warnings = Private::ApplyLogConfig(Config.GetRootView(), ELogHistory::Configured, Settings);
	for (const auto Key : {"ConsoleLevel", "QueueCapacity", "MaxFileSizeMiB", "MaxSessions"})
		EXPECT_TRUE(std::ranges::any_of(Warnings, [Key](const auto& Warning) { return Warning.contains(Key); }));
	EXPECT_EQ(Settings.ConsoleLevel, Defaults.ConsoleLevel);
	EXPECT_EQ(Settings.FileLevel, ELogLevel::Debug);
	EXPECT_EQ(Settings.QueueCapacity, Defaults.QueueCapacity);
	EXPECT_EQ(Settings.MaxFileSizeBytes, Defaults.MaxFileSizeBytes);
	EXPECT_EQ(Settings.MaxSessions, Defaults.MaxSessions);
	EXPECT_EQ(Settings.HistoryCapacity, Defaults.HistoryCapacity);
}
