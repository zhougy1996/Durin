#include "Logging/Logger.h"
#include "Logging/LogConfig.h"
#include "Logging/LogConsole.h"
#include "Logging/LogDispatchQueue.h"
#include "Logging/LogFile.h"
#include "Logging/LogMacros.h"
#include "Diagnostics/ProcessCrashContext.h"
#include "Profiling/Profiling.h"

#include "CoreGlobals.h"
#include "HAL/Platform.h"
#include "Misc/AppConfig.h"
#include "Misc/EmergencyOutput.h"
#include "Misc/FilePath.h"
#include "Misc/Paths.h"
#include "Misc/RuntimePaths.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		constexpr uint32 MaxHistoryCapacity = 65536;
		constexpr uint32 MinReadBatchSize = 1;
		constexpr uint32 MaxReadBatchSize = 4096;

		auto FormatMessageText(const FLogRecord& Record) -> std::string
		{
			auto Text = std::format("[{}][{}] {}\n", LogLevelName(Record.Level), Record.Module, Record.Message);
			std::ranges::replace(Text, '\033', '?');
			return Text;
		}
	}

	auto LogLevelName(ELogLevel Level) -> const char*
	{
		switch (Level)
		{
		case ELogLevel::Trace: return "Trace";
		case ELogLevel::Debug: return "Debug";
		case ELogLevel::Info: return "Info";
		case ELogLevel::Warn: return "Warn";
		case ELogLevel::Error: return "Error";
		case ELogLevel::Fatal: return "Fatal";
		default: return "Unknown";
		}
	}

	class FLogger::FImpl
	{
	public:
		auto BuildRecord(ELogLevel Level, std::source_location Loc, std::string_view Module,
			std::string Message) const -> FLogRecord
		{
			FLogRecord Record(Module);
			Record.Timestamp = std::chrono::system_clock::now();
			Record.Level = Level;
			Record.ThreadId = FPlatformLTS::GetCurrentThreadId();
			if (const FRunnableThread* CurrentThread = GetCurrentThread()) Record.ThreadName = CurrentThread->GetThreadName();
			else if (GIsGameThreadIdInitialized && Record.ThreadId == GGameThreadId) Record.ThreadName = "GameThread";
			else Record.ThreadName = "Unknown";
			Record.File = Loc.file_name();
			Record.Line = Loc.line();
			Record.Function = Loc.function_name();
			Record.Message = std::move(Message);
			return Record;
		}

		auto DispatchLoop() -> void
		{
			DURIN_PROFILE_THREAD("Logging");
			const auto Interval = std::chrono::milliseconds(Settings.FlushIntervalMilliseconds);
			auto NextFlush = std::chrono::steady_clock::now() + Interval;
			for (;;)
			{
				auto Item = Queue.TakeUntil(NextFlush);
				using FQueue = Private::FLogDispatchQueue;
				if (const auto* Stop = std::get_if<FQueue::EStop>(&Item); Stop && *Stop == FQueue::EStop::Closed)
				{
					FlushSinks();
					return;
				}
				if (const auto* Drops = std::get_if<FQueue::FDrops>(&Item))
				{
					const auto [Trace, Debug, Info, Warn] = Drops->Counts;
					auto Summary = BuildRecord(ELogLevel::Warn, std::source_location::current(), "Core",
						std::format("Dropped {} log records (trace {}, debug {}, info {}, warn {}) because the async queue was full.",
							Trace + Debug + Info + Warn, Trace, Debug, Info, Warn));
					Summary.Sequence = Drops->Sequence;
					Item = std::move(Summary);
				}
				if (const auto* Record = std::get_if<FLogRecord>(&Item))
				{
					try { ProcessRecord(*Record); }
					catch (const std::exception&)
					{
						Private::WriteEmergency("Log record output failed.\n");
					}
					PublishProcessCrashLogProcessed(Record->Sequence);
				}
				auto* Marker = std::get_if<std::promise<void>>(&Item);
				if (Marker || std::chrono::steady_clock::now() >= NextFlush)
				{
					FlushSinks();
					if (Marker) Marker->set_value();
					NextFlush = std::chrono::steady_clock::now() + Interval;
				}
			}
		}

		auto AppendHistory(const FLogRecord& Record) -> void
		{
			std::scoped_lock Lock(HistoryMutex);
			if (History->size() == Settings.HistoryCapacity) History->pop_front();
			History->push_back(Record);
		}

		auto ReadRecords(uint64 NextSequence, uint32 MaxRecords) const -> FLogReadResult
		{
			FLogReadResult Result;
			Result.NextSequence = NextSequence;
			const uint32 BatchSize = std::clamp(MaxRecords, MinReadBatchSize, MaxReadBatchSize);
			std::scoped_lock Lock(HistoryMutex);
			if (!History || History->empty()) return Result;

			Result.OldestAvailableSequence = History->front().Sequence;
			Result.NewestAvailableSequence = History->back().Sequence;
			uint64 ReadSequence = NextSequence;
			if (ReadSequence < Result.OldestAvailableSequence)
			{
				Result.EvictedRecordCount = Result.OldestAvailableSequence - ReadSequence;
				ReadSequence = Result.OldestAvailableSequence;
			}
			const auto First = std::ranges::lower_bound(*History, ReadSequence, {}, &FLogRecord::Sequence);
			const size_t Available = static_cast<size_t>(std::distance(First, History->end()));
			const size_t Count = std::min<size_t>(Available, BatchSize);
			Result.Records.reserve(Count);
			for (auto Iterator = First; Iterator != History->end() && Result.Records.size() < Count; ++Iterator)
			{
				Result.Records.push_back(*Iterator);
			}
			if (!Result.Records.empty()) Result.NextSequence = Result.Records.back().Sequence + 1;
			return Result;
		}

		auto MinimumOutputLevel() const -> ELogLevel
		{
			if (History) return ELogLevel::Trace;
			if (!ConsoleEnabled && !File.IsOpen()) return ELogLevel::Error;
			return std::min(ConsoleEnabled ? Settings.ConsoleLevel : ELogLevel::Fatal,
				File.IsOpen() ? Settings.FileLevel : ELogLevel::Fatal);
		}

		auto DisableFile() -> void
		{
			File.Close();
			MinimumLevel.store(MinimumOutputLevel(), std::memory_order_relaxed);
			Private::WriteEmergency("Log file write or flush failed. File logging disabled.\n");
		}

		auto ProcessRecord(const FLogRecord& Record) -> void
		{
			if (History) AppendHistory(Record);
			const bool ToConsole = ConsoleEnabled && Record.Level != ELogLevel::Fatal && Record.Level >= Settings.ConsoleLevel;
			const bool ToFile = File.IsOpen() && Record.Level >= Settings.FileLevel;
			if (!ToConsole && !ToFile)
			{
				if (!ConsoleEnabled && !File.IsOpen() && Record.Level == ELogLevel::Error) WriteFallback(Record);
				return;
			}

			const auto Time = std::chrono::system_clock::to_time_t(Record.Timestamp);
			std::tm Local{};
#if defined(_WIN32)
			localtime_s(&Local, &Time);
#else
			localtime_r(&Time, &Local);
#endif
			char Stamp[32]{};
			std::strftime(Stamp, sizeof(Stamp), "%Y-%m-%d %H:%M:%S", &Local);
			const auto Text = FormatMessageText(Record);
			if (ToConsole && !Private::WriteLogConsole(Settings.Console, Record.Level, std::format("[{}]{}", Stamp + 11, Text)))
			{
				ConsoleEnabled = false;
				MinimumLevel.store(MinimumOutputLevel(), std::memory_order_relaxed);
				Private::WriteEmergency("Console log write failed.\n");
				Private::WriteEmergency(Text);
			}
			if (ToFile)
			{
				const auto Source = std::string_view(Record.File).substr(Record.File.find_last_of("/\\") + 1);
				const auto Millis = std::chrono::duration_cast<std::chrono::milliseconds>(Record.Timestamp.time_since_epoch()).count() % 1000;
				auto Line = std::format("[{}.{:03}][#{}][{}:{}][{}:{}]", Stamp, Millis, Record.Sequence,
					Record.ThreadId, Record.ThreadName, Source, Record.Line);
				std::ranges::replace(Line, '\033', '?');
				Line += Text;
				if (!File.Write(Line))
				{
					DisableFile();
					if (!ToConsole && Record.Level != ELogLevel::Fatal) Private::WriteEmergency(Text);
				}
			}
		}

		auto FlushSinks() -> void
		{
			if (File.IsOpen() && !File.Flush()) DisableFile();
		}

		auto WriteFallback(const FLogRecord& Record) const -> void
		{
			Private::WriteEmergency(FormatMessageText(Record));
		}

		std::mutex LifecycleMutex;
		Private::FLogDispatchQueue Queue{PublishProcessCrashLogAccepted};
		FLogSettings Settings;
		std::jthread DispatchThread;

		mutable std::mutex HistoryMutex;
		std::optional<std::deque<FLogRecord>> History;
		// Producers never inspect session settings or sink lifetimes.
		std::atomic<ELogLevel> MinimumLevel{ELogLevel::Trace};

		bool ConsoleEnabled = true;
		Private::FLogFile File;
	};

	FLogger::FLogger() : Impl(std::make_unique<FImpl>())
	{
	}

	FLogger::~FLogger()
	{
		Shutdown();
	}

	auto FLogger::Get() -> FLogger&
	{
		static FLogger Instance;
		return Instance;
	}

	auto FLogger::LogFatal(std::source_location Loc, std::string_view Module,
		std::string_view Message) const noexcept -> void
	{
		char Line[1280];
		const int Count = std::snprintf(Line, sizeof(Line), "[Fatal][%.*s] %.*s\n",
			static_cast<int>(std::min<size_t>(Module.size(), 192)), Module.empty() ? "" : Module.data(),
			static_cast<int>(std::min<size_t>(Message.size(), 1024)), Message.empty() ? "" : Message.data());
		if (Count > 0) Private::WriteEmergency({Line, std::min(static_cast<size_t>(Count), sizeof(Line) - 1)});
		try
		{
			Impl->Queue.Submit(Impl->BuildRecord(ELogLevel::Fatal, Loc, Module, std::string(Message.substr(0, 1024))));
		}
		catch (...) {} // The caller must still reach its termination policy.
	}

	auto FLogger::LogInternal(ELogLevel Level, std::source_location Loc, std::string_view Module,
		std::string_view Fmt, std::format_args Args) const -> void
	{
		if (Level < Impl->MinimumLevel.load(std::memory_order_relaxed)) return;
		std::string Message;
		try
		{
			Message = std::vformat(Fmt, Args);
		}
		catch (const std::exception& Error)
		{
			Message = std::format("Log formatting failed: {} (format: {})", Error.what(), Fmt);
		}
		FLogRecord Record = Impl->BuildRecord(Level, Loc, Module, std::move(Message));
		if (!Impl->Queue.Submit(std::move(Record))) Impl->WriteFallback(Record);
	}

	auto FLogger::ReadRecords(uint64 NextSequence, uint32 MaxRecords) const -> FLogReadResult
	{
		return Impl->ReadRecords(NextSequence, MaxRecords);
	}

	auto FLogger::Initialize(const FLogSettings& InSettings) -> bool
	{
		std::scoped_lock LifecycleLock(Impl->LifecycleMutex);
		if (Impl->DispatchThread.joinable()) return true;

		FLogSettings Settings = InSettings;
		Settings.QueueCapacity = std::clamp(Settings.QueueCapacity, 256u, 1024u * 1024u);
		Settings.HistoryCapacity = std::min(Settings.HistoryCapacity, MaxHistoryCapacity);
		Settings.FlushIntervalMilliseconds = std::clamp(Settings.FlushIntervalMilliseconds, 50u, 60000u);
		Settings.MaxFileSizeBytes = std::clamp<uint64>(Settings.MaxFileSizeBytes, 1024ull, 1024ull * 1024ull * 1024ull);
		Settings.MaxFilesPerSession = std::clamp(Settings.MaxFilesPerSession, 1u, 100u);
		Settings.MaxSessions = std::clamp(Settings.MaxSessions, 1u, 1000u);
		if (Settings.LogDirectory.empty()) Settings.LogDirectory = FilePathFromUtf8(FPaths::LaunchLogsDir());
		PublishProcessCrashLogProcessed(0);
		PublishProcessCrashLogAccepted(0);
		PublishProcessCrashLogPath("");
		Impl->Settings = std::move(Settings);
		Impl->ConsoleEnabled = true;
		std::optional<FLogRecord> Warning;
		bool Opened = false;
		try { Opened = Impl->File.Open(Impl->Settings); }
		catch (const std::filesystem::filesystem_error&) {}
		if (!Opened)
		{
			Impl->File.Close();
			Private::WriteEmergency("Could not open session log. File logging disabled.\n");
			if (const auto* Context = GetRuntimePathContext(); Context && Context->bStaged) return false;
			Warning = Impl->BuildRecord(ELogLevel::Warn, std::source_location::current(), "Core",
				"Could not open session log. File logging disabled.");
		}
		if (Impl->Settings.HistoryCapacity)
		{
			std::scoped_lock Lock(Impl->HistoryMutex);
			Impl->History.emplace();
		}

		Impl->Queue.Open(Impl->Settings.QueueCapacity, std::move(Warning));
		Impl->MinimumLevel.store(Impl->MinimumOutputLevel(), std::memory_order_relaxed);
		Impl->DispatchThread = std::jthread([Impl = Impl.get()] { Impl->DispatchLoop(); });
		return true;
	}

	auto FLogger::Flush() -> void
	{
		std::future<void> Done;
		{
			std::scoped_lock LifecycleLock(Impl->LifecycleMutex);
			Done = Impl->Queue.RequestFlush();
		}
		if (Done.valid()) Done.get();
	}

	auto FLogger::Shutdown() -> void
	{
		std::scoped_lock LifecycleLock(Impl->LifecycleMutex);
		if (!Impl->DispatchThread.joinable()) return;
		Impl->MinimumLevel.store(ELogLevel::Trace, std::memory_order_relaxed);
		Impl->Queue.Close();
		Impl->DispatchThread.join();
		// A sink failure during drain may have raised the admission threshold.
		Impl->File.Close();
		Impl->MinimumLevel.store(ELogLevel::Trace, std::memory_order_relaxed);
		std::scoped_lock Lock(Impl->HistoryMutex);
		Impl->History.reset();
	}

	auto LoggerInit(ELogConsole Console, ELogHistory History, std::filesystem::path LogDirectory) -> bool
	{
		FLogSettings Settings;
#if DURIN_BUILD_SHIPPING
		Settings.ConsoleLevel = ELogLevel::Info;
		Settings.FileLevel = ELogLevel::Info;
#endif
		Settings.Console = Console;
		Settings.LogDirectory = std::move(LogDirectory);
		Settings.RuntimeVariant = DURIN_RUNTIME_VARIANT;
		const auto Warnings = Private::ApplyLogConfig(GetModuleConfig("Core").GetView("Logging"), History, Settings);
		if (!FLogger::Get().Initialize(Settings)) return false;
		for (const auto& Warning : Warnings) DURIN_WARN("{}. Using the configured default.", Warning);
		return true;
	}

	auto LoggerShutdown() -> void
	{
		FLogger::Get().Shutdown();
	}
} // namespace Durin
