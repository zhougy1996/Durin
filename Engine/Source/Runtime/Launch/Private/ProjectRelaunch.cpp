#include "ProjectRelaunch.h"
#include "Misc/FilePath.h"
#include "Project/Project.h"
#include "HAL/PlatformProcess.h"
#include "Json/Json.h"
#include "Misc/FileHelper.h"

namespace Durin
{
	auto LaunchPendingEditorRelaunch(const std::optional<std::string>& RequestFile) -> std::expected<void, FProjectError>
	{
		auto Arguments = TakePendingEditorRelaunchArguments();
		if (!Arguments) return {};
		if (RequestFile)
		{
			FJsonDocument Request;
			auto Array = Request.GetMutableRoot();
			Array.EnsureArray();
			for (const auto& Argument : *Arguments) Array.AppendValue(Argument);
			const auto Json = Request.ToString();
			const auto Saved = FFileHelper::SaveArrayToNewFile(
				std::as_bytes(std::span(Json)), FilePathFromUtf8(*RequestFile));
			if (!Saved)
				return std::unexpected(FProjectError{EProjectError::Relaunch, Saved.error().GetMessage()});
			return {};
		}
		FProcessLaunchOptions Options;
		Options.Arguments.push_back(std::format("--wait-for-process={}", FPlatformProcess::CurrentProcessId()));
		Options.Arguments.insert(Options.Arguments.end(), Arguments->begin(), Arguments->end());
		if (const auto Launched = FPlatformProcess::LaunchProcess(FPlatformProcess::ExecutablePath(), Options); !Launched)
			return std::unexpected(FProjectError{EProjectError::Relaunch, Launched.error().ToString()});
		return {};
	}

}
