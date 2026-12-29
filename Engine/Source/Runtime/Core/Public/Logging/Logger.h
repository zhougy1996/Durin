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

	// Configures asynchronous queueing, optional record delivery, and rotating file sinks.
	struct FLogSettings
	{
		ELogLevel ConsoleLevel = ELogLevel::Debug;
		ELogLevel FileLevel = ELogLevel::Trace;
		ELogConsole Console = ELogConsole::Stdout;
		uint32 QueueCapacity = 8192;
		uint32 PendingLogCapacity = 0; // Zero disables delivery to an in-process consumer.
		uint32 FlushIntervalMilliseconds = 1000;
		uint64 MaxFileSizeBytes = 20ull * 1024ull * 1024ull;
		uint32 MaxFilesPerSession = 5;
		uint32 MaxSessions = 10;
		std::filesystem::path LogDirectory;
		std::string RuntimeVariant = "Durin";
	};

	struct FPendingLogs
	{
		std::deque<FLogRecord> Records;
		uint64 Skipped = 0;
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

		// A full queue drops Trace through Warn and sends Error to stderr.
		// Fatal reports directly to stderr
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

		// Transfer unread records and the overflow count to the session's single consumer.
		CORE_API auto DrainPendingLogs() -> FPendingLogs;

		CORE_API auto Initialize(const FLogSettings& Settings) -> bool;
		CORE_API auto Shutdown() -> void;

	private:
		CORE_API auto LogFatal(std::source_location Loc, std::string_view Module,
			std::string_view Message) const noexcept -> void;

		CORE_API auto LogInternal(ELogLevel Level, std::source_location Loc, std::string_view Module,
			std::string_view Fmt, std::format_args Args) const -> void;

		class FImpl;
		std::unique_ptr<FImpl> Impl;
	};

	// Reads the already published Core.Logging section. The host owns stream, pending capacity and path selection.
	[[nodiscard]] CORE_API auto LoggerInit(ELogConsole Console, uint32 PendingLogCapacity, std::filesystem::path LogDirectory = {}) -> bool;
	CORE_API auto LoggerShutdown() -> void;
} // namespace Durin
