#include "LaunchArguments.h"

#include "Misc/Build.h"

namespace Durin
{
	namespace
	{
		struct FParsedLaunchArguments
		{
			FLaunchRequest Request;
			std::unordered_set<std::string> SeenOptions;
		};

		auto Failure(std::string_view Option, std::string Message)
			-> FLaunchArgumentResult
		{
			return {.Error = FLaunchArgumentError{
				.ExitCode = 2,
				.Option = std::string(Option),
				.Message = std::move(Message)}};
		}

		auto MarkUnique(
			FParsedLaunchArguments& Parsed,
			std::string_view Option,
			FLaunchArgumentResult& OutFailure) -> bool
		{
			if (Parsed.SeenOptions.emplace(Option).second) return true;
			OutFailure = Failure(Option, "may be specified only once");
			return false;
		}

		template <typename T>
		auto ParsePositiveInteger(
			std::string_view Option,
			std::string_view Text,
			T& OutValue) -> FLaunchArgumentResult
		{
			if (Text.empty()) return Failure(Option, "requires a non-empty numeric value");
			const auto [End, Error] = std::from_chars(
				Text.data(), Text.data() + Text.size(), OutValue);
			if (Error == std::errc::result_out_of_range)
				return Failure(Option, "value is outside the supported range");
			if (Error != std::errc{} || End != Text.data() + Text.size() || OutValue == 0)
				return Failure(Option, "requires a positive integer without trailing text");
			return {.Request = FLaunchRequest{}};
		}

		auto IsSupportedNativeCrashFixture(std::string_view Fixture) -> bool
		{
			return Fixture == "access-read"
				|| Fixture == "access-write"
				|| Fixture == "access-execute"
				|| Fixture == "terminate"
				|| Fixture == "worker-access-read"
				|| Fixture == "simultaneous-access";
		}

		auto ParseSyntax(std::span<const std::string_view> Arguments)
			-> std::variant<FParsedLaunchArguments, FLaunchArgumentError>
		{
			FParsedLaunchArguments Parsed;
			for (size_t Index = 0; Index < Arguments.size(); ++Index)
			{
				const std::string_view Argument = Arguments[Index];
				const size_t Equals = Argument.find('=');
				const std::string_view Option = Equals == std::string_view::npos
					? Argument : Argument.substr(0, Equals);
				const std::string_view Value = Equals == std::string_view::npos
					? std::string_view{} : Argument.substr(Equals + 1);
				FLaunchArgumentResult Duplicate;

				if (Option == "--startup-command-arg" && Equals != std::string_view::npos)
				{
					Parsed.Request.Automation.StartupCommand.Arguments.emplace_back(Value);
					continue;
				}
				if (!MarkUnique(Parsed, Option, Duplicate)) return *Duplicate.Error;

				if (Option == "--wait-for-process" && Equals != std::string_view::npos)
				{
					uint32 ProcessId = 0;
					if (auto Result = ParsePositiveInteger(Option, Value, ProcessId); !Result)
						return *Result.Error;
					Parsed.Request.ProcessCoordination.WaitForProcessId = ProcessId;
				}
				else if (Option == "--relaunch-request" && Equals != std::string_view::npos)
				{
					if (Value.empty()) return FLaunchArgumentError{2, "--relaunch-request", "requires a file path"};
					Parsed.Request.ProcessCoordination.RelaunchRequestFile = std::string(Value);
				}
				else if (Option == "--exit-after-ticks" && Equals != std::string_view::npos)
				{
					uint64 TickCount = 0;
					if (auto Result = ParsePositiveInteger(Option, Value, TickCount); !Result)
						return *Result.Error;
					Parsed.Request.Automation.ExitAfterTicks = TickCount;
				}
				else if (Argument == "--project-browser") Parsed.Request.Host.bOpenProjectBrowser = true;
				else if (Argument == "--startup-diagnostics") Parsed.Request.bStartupDiagnostics = true;
                else if (Argument == "--source-game") Parsed.Request.Host.bSourceGame = true;
                else if (Option == "--engine-root" && Equals != std::string_view::npos) Parsed.Request.Host.EngineRoot=std::string(Value);
                else if (Option == "--runtime-manifest" && Equals != std::string_view::npos) Parsed.Request.Host.RuntimeManifest=std::string(Value);
                else if (Option == "--cook-root" && Equals != std::string_view::npos) Parsed.Request.Host.CookRoot=std::string(Value);
                else if (Option == "--user-data-root" && Equals != std::string_view::npos) Parsed.Request.Host.UserDataRoot=std::string(Value);
                else if (Option == "--migrate-user-config" && Equals != std::string_view::npos) Parsed.Request.Host.LegacyUserConfig=std::string(Value);
				else if (Option == "--project" && Equals != std::string_view::npos)
					Parsed.Request.Host.ProjectFile = std::string(Value);
				else if (Argument == "--project")
				{
					if (Index + 1 >= Arguments.size()
						|| Arguments[Index + 1].empty()
						|| Arguments[Index + 1].starts_with("--"))
						return FLaunchArgumentError{2, "--project", "requires a following non-empty path"};
					Parsed.Request.Host.ProjectFile = std::string(Arguments[++Index]);
				}
				else if (Option == "--startup-command" && Equals != std::string_view::npos)
					Parsed.Request.Automation.StartupCommand.Name = std::string(Value);
				else if (Option == "--native-crash-fixture" && Equals != std::string_view::npos)
					Parsed.Request.CrashTest.NativeCrashFixture = std::string(Value);
				else if (Option == "--native-crash-saved" && Equals != std::string_view::npos)
					Parsed.Request.CrashTest.NativeCrashSavedRoot = std::string(Value);
				else if (Argument == "--native-crash-disable-dump") Parsed.Request.CrashTest.bDisableNativeCrashDump = true;
				else if (Argument == "--native-crash-force-collision") Parsed.Request.CrashTest.bForceNativeCrashCollision = true;
				else if (Argument == "--native-crash-fault-writer") Parsed.Request.CrashTest.bFaultNativeCrashWriter = true;
				else return FLaunchArgumentError{2, std::string(Argument), "is not a recognized Launch option"};
			}
			return Parsed;
		}

		auto ValidateSemantics(FParsedLaunchArguments Parsed) -> FLaunchArgumentResult
		{
			FLaunchRequest& Request = Parsed.Request;
            if (Request.Host.RuntimeManifest && (Request.Host.bSourceGame || Request.Host.EngineRoot || Request.Host.ProjectFile))
                return Failure("--runtime-manifest","conflicts with source Game/project arguments");
            if (Request.Host.bSourceGame && (!Request.Host.EngineRoot || !Request.Host.ProjectFile))
                return Failure("--source-game","requires --engine-root and --project");
            if (Request.Host.EngineRoot && !Request.Host.bSourceGame)
                return Failure("--engine-root","requires --source-game");
            if (Request.Host.CookRoot && !Request.Host.bSourceGame)
                return Failure("--cook-root","requires --source-game");
            if ((Request.Host.UserDataRoot || Request.Host.LegacyUserConfig) && Request.Host.bSourceGame)
                return Failure("--user-data-root/--migrate-user-config","requires staged Game mode");
            if ((Request.Host.UserDataRoot && Request.Host.UserDataRoot->empty()) || (Request.Host.LegacyUserConfig && Request.Host.LegacyUserConfig->empty()))
                return Failure("--user-data-root/--migrate-user-config","requires a non-empty absolute path");
			if (Request.Host.ProjectFile && Request.Host.ProjectFile->empty())
				return Failure("--project", "requires a non-empty path");
			if (Request.Automation.StartupCommand.Name
				&& Request.Automation.StartupCommand.Name->empty())
				return Failure("--startup-command", "requires a non-empty command name");
			if (!Request.Automation.StartupCommand.Name
				&& !Request.Automation.StartupCommand.Arguments.empty())
				return Failure("--startup-command-arg", "requires exactly one --startup-command");


			if (Request.Automation.StartupCommand.Name
				&& (Request.Automation.ExitAfterTicks || Request.Host.bOpenProjectBrowser))
				return Failure("--startup-command", "conflicts with tick-exit and project-browser modes");

			FLaunchCrashTestRequest& CrashTest = Request.CrashTest;
			if (CrashTest.NativeCrashFixture && CrashTest.NativeCrashFixture->empty())
				return Failure("--native-crash-fixture", "requires a non-empty fixture name");
			if (CrashTest.NativeCrashFixture
				&& !IsSupportedNativeCrashFixture(*CrashTest.NativeCrashFixture))
				return Failure("--native-crash-fixture", "has an unsupported fixture name");
			if (CrashTest.NativeCrashSavedRoot && CrashTest.NativeCrashSavedRoot->empty())
				return Failure("--native-crash-saved", "requires a non-empty path");
#if DURIN_BUILD_SHIPPING
			if (CrashTest.NativeCrashFixture
				|| CrashTest.NativeCrashSavedRoot
				|| CrashTest.bDisableNativeCrashDump
				|| CrashTest.bForceNativeCrashCollision
				|| CrashTest.bFaultNativeCrashWriter)
				return Failure("diagnostic option", "is unavailable in Shipping builds");
#endif
			return {.Request = std::move(Request)};
		}
	}

	auto ParseLaunchArguments(std::span<const std::string_view> Arguments)
		-> FLaunchArgumentResult
	{
		auto Parsed = ParseSyntax(Arguments);
		if (const auto* Error = std::get_if<FLaunchArgumentError>(&Parsed))
			return {.Error = *Error};
		return ValidateSemantics(std::get<FParsedLaunchArguments>(std::move(Parsed)));
	}
}
