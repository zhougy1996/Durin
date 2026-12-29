#pragma once

#include "Logging/Logger.h"
#include "Misc/StringHelper.h"
#include "Yaml/Yaml.h"

namespace Durin::Private
{
	// Decode into the host defaults. Initialize applies the same operational
	// limits to configured and directly supplied settings.
	inline auto ApplyLogConfig(const FYamlNodeView& Logging, ELogHistory History, FLogSettings& Settings) -> std::vector<std::string>
	{
		if (History == ELogHistory::Disabled) Settings.HistoryCapacity = 0;
		if (!Logging.IsValid()) return {};
		if (!Logging.IsMap()) return {"Core.Logging must be a map"};

		std::vector<std::string> Warnings;
		const auto ReadLevel = [&](std::string_view Key, ELogLevel& Level) {
			const auto Node = Logging.GetView(Key);
			if (!Node.IsValid()) return;
			const auto Text = Node.GetString();
			const auto Value = StringUtils::FoldAscii(Text);
			if (Value == "trace") Level = ELogLevel::Trace;
			else if (Value == "debug") Level = ELogLevel::Debug;
			else if (Value == "info") Level = ELogLevel::Info;
			else if (Value == "warn" || Value == "warning") Level = ELogLevel::Warn;
			else if (Value == "error") Level = ELogLevel::Error;
			else if (Value == "fatal" || Value == "critical") Level = ELogLevel::Fatal;
			else Warnings.push_back(std::format("Invalid log level Logging.{}={}", Key, Text));
		};
		const auto ReadNumber = [&]<typename T>(std::string_view Key, T& Field, uint64 Unit = 1) {
			const auto Node = Logging.GetView(Key);
			if (!Node.IsValid()) return;
			uint64 Value;
			if (!Node.GetValue(Value) || Value > std::numeric_limits<T>::max() / Unit)
			{
				Warnings.push_back(std::format("Invalid unsigned value Logging.{}={}", Key, Node.GetString()));
				return;
			}
			Field = static_cast<T>(Value * Unit);
		};
		ReadLevel("ConsoleLevel", Settings.ConsoleLevel);
		ReadLevel("FileLevel", Settings.FileLevel);
		ReadNumber("QueueCapacity", Settings.QueueCapacity);
		if (History == ELogHistory::Configured) ReadNumber("HistoryCapacity", Settings.HistoryCapacity);
		ReadNumber("FlushIntervalMilliseconds", Settings.FlushIntervalMilliseconds);
		ReadNumber("MaxFileSizeMiB", Settings.MaxFileSizeBytes, 1024 * 1024);
		ReadNumber("MaxFilesPerSession", Settings.MaxFilesPerSession);
		ReadNumber("MaxSessions", Settings.MaxSessions);
		return Warnings;
	}
}
