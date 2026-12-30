#pragma once

#include "GenericPlatform/GenericPlatformProcess.h"
#include "Misc/FilePath.h"
#include "Misc/StringConvert.h"

namespace Durin::Detail
{
	inline auto InvalidProcessLaunch(std::string_view Executable, std::string Message) -> FPlatformProcessError
	{
		return {EPlatformProcessError::InvalidArguments, std::move(Message), std::string(Executable)};
	}

	inline auto ValidateProcessLaunch(std::string_view Executable, const FProcessLaunchOptions& Options)
		-> std::expected<void, FPlatformProcessError>
	{
		if (Executable.empty() || !StringUtils::IsValidUtf8WithoutNulls(Executable))
			return std::unexpected(InvalidProcessLaunch(Executable, "Executable must be nonempty UTF-8 without NULs."));
		if (!FilePathFromUtf8(Executable).is_absolute())
			return std::unexpected(InvalidProcessLaunch(Executable, "Executable must be an absolute path; PATH search is not performed."));
		for (const auto& Argument : Options.Arguments)
			if (!StringUtils::IsValidUtf8WithoutNulls(Argument))
				return std::unexpected(InvalidProcessLaunch(Executable, "Arguments must be UTF-8 without NULs."));
		const auto& Directory = Options.WorkingDirectory;
		if (!Directory.empty() && (!Directory.is_absolute()
			|| Directory.native().find(std::filesystem::path::value_type{}) != Directory.native().npos))
			return std::unexpected(InvalidProcessLaunch(Executable, "Working directory must be absolute and contain no NULs."));
		for (const auto& [Name, Value] : Options.EnvironmentOverrides)
			if (Name.empty() || Name.find('=') != Name.npos || !StringUtils::IsValidUtf8WithoutNulls(Name) || (Value && !StringUtils::IsValidUtf8WithoutNulls(*Value)))
				return std::unexpected(InvalidProcessLaunch(Executable, "Environment overrides require nonempty UTF-8 names without '=' or NULs and UTF-8 values without NULs."));
		return {};
	}
}
