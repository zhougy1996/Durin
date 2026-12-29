#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"

#include "CoreAPI.h"

namespace Durin
{
	// Orders log severity from diagnostic tracing through unrecoverable failure.
	enum class ELogLevel
	{
		Trace,
		Debug,
		Info,
		Warn,
		Error,
		Fatal,
	};

	CORE_API auto LogLevelName(ELogLevel Level) -> const char*;

	// Captures an immutable log event with source and thread provenance.
	struct FLogRecord
	{
		FLogRecord() = default;
		explicit FLogRecord(std::string_view InModule) : Module(InModule) {}

		std::chrono::system_clock::time_point Timestamp;
		ELogLevel Level = ELogLevel::Info;
		std::string Module;
		std::string Message;

		uint64 Sequence = 0;
		uint32 ThreadId = 0;
		std::string ThreadName;
		std::string File;
		uint32 Line = 0;
		std::string Function;
	};

	enum class ELogConsole { Stdout, Stderr };
	enum class ELogHistory { Disabled, Configured };

	// Configures asynchronous queueing, retained history, and rotating file sinks.
	struct FLogSettings
	{
		ELogLevel ConsoleLevel = ELogLevel::Debug;
		ELogLevel FileLevel = ELogLevel::Trace;
		ELogConsole Console = ELogConsole::Stdout;
		uint32 QueueCapacity = 8192;
		uint32 HistoryCapacity = 0; // Zero disables retention.
		uint32 FlushIntervalMilliseconds = 1000;
		uint64 MaxFileSizeBytes = 20ull * 1024ull * 1024ull;
		uint32 MaxFilesPerSession = 5;
		uint32 MaxSessions = 10;
		std::filesystem::path LogDirectory;
		std::string RuntimeVariant = "Durin";
	};

	// Returns a history window and the sequence bounds needed to detect eviction.
	struct FLogReadResult
	{
		std::vector<FLogRecord> Records;
		uint64 OldestAvailableSequence = 0;
		uint64 NewestAvailableSequence = 0;
		uint64 NextSequence = 1;
		uint64 EvictedRecordCount = 0;
	};

	// Owns the process-wide asynchronous logging pipeline and its output sinks.
	class FLogger
	{
	public:
		CORE_API FLogger();
		CORE_API ~FLogger();

		FLogger(const FLogger&) = delete;
		auto operator=(const FLogger&) -> FLogger& = delete;

		CORE_API static auto Get() -> FLogger&;

		// Error waits only for queue space. Fatal reports directly to stderr
		// and tries ordinary recording without waiting. The caller owns termination.
		template<typename... Args>
		void Log(ELogLevel Level, std::source_location Loc, std::string_view Module, std::format_string<Args...> Fmt, Args&&... args)
		{
			if (Level == ELogLevel::Fatal)
			{
				char Buffer[1024];
				try
				{
					const auto Result = std::format_to_n(Buffer, sizeof(Buffer), Fmt, std::forward<Args>(args)...);
					LogFatal(Loc, Module, {Buffer, static_cast<size_t>(Result.out - Buffer)});
				}
				catch (...) { LogFatal(Loc, Module, Fmt.get()); }
				return;
			}
			LogInternal(Level, Loc, Module, Fmt.get(), std::make_format_args(args...));
		}

		// Start each session at sequence 1. Batches own their records and report
		// eviction gaps. Empty or disabled history preserves the requested cursor.
		CORE_API auto ReadRecords(uint64 NextSequence, uint32 MaxRecords = 512) const -> FLogReadResult;

		CORE_API auto Initialize(const FLogSettings& Settings) -> bool;
		// Wait for output attempts and sink flushes through the current queue prefix.
		CORE_API auto Flush() -> void;
		CORE_API auto Shutdown() -> void;

	private:
		CORE_API auto LogFatal(std::source_location Loc, std::string_view Module,
			std::string_view Message) const noexcept -> void;

		CORE_API auto LogInternal(ELogLevel Level, std::source_location Loc, std::string_view Module,
			std::string_view Fmt, std::format_args Args) const -> void;

		class FImpl;
		std::unique_ptr<FImpl> Impl;
	};

	// Reads the already published Core.Logging section. The host owns stream, history and path selection.
	[[nodiscard]] CORE_API auto LoggerInit(ELogConsole Console, ELogHistory History, std::filesystem::path LogDirectory = {}) -> bool;
	CORE_API auto LoggerShutdown() -> void;
} // namespace Durin
