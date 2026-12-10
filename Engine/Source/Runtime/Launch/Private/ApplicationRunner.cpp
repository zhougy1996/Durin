#include "ApplicationProcess.h"

#include "CoreGlobals.h"
#include "Diagnostics/ProcessCrashContext.h"
#include "EngineLoop.h"
#include "HAL/PlatformProcess.h"
#include "LaunchArguments.h"
#include "Project/Project.h"
#include "ProjectRelaunch.h"
#include "Misc/StartupCommand.h"
#include "Misc/Version.h"
#include "Misc/RuntimePaths.h"
#include "Misc/Paths.h"
#include "Profiling/Profiling.h"
#include "ProcessCrashServices.h"

namespace Durin
{
	namespace
	{
		// Restores the previously installed process handlers on every ordinary return.
		class FProcessCrashHandlerGuard
		{
		public:
			~FProcessCrashHandlerGuard() { UninstallProcessCrashHandler(); }
		};

		auto WriteArgumentError(const FLaunchArgumentError& Error) -> void
		{
			std::fprintf(stderr, "Durin: option '%s' %s.\n",
				Error.Option.c_str(), Error.Message.c_str());
		}

		auto RunEngineFrames(FEngineLoop& EngineLoop, const FLaunchAutomationRequest& Automation) -> int
		{
			int ProcessResult = 0;
			std::optional<uint64> RunningTickBaseline;
			const bool bAutomated = Automation.ExitAfterTicks || Automation.StartupCommand.Name;
			while (!IsEngineExitRequested())
			{
				const auto BeforeTick = EngineLoop.GetCompletedRunningTicks();
				EngineLoop.Tick();
				std::string StartupError;
				const auto StartupState = bAutomated && !RunningTickBaseline
					? EngineLoop.GetStartupCompletion(StartupError) : EngineLoop.GetStartupState();
				if (!IsEngineExitRequested() && StartupState == EHostStartupState::Failed
					&& (!DURIN_WITH_EDITOR || bAutomated))
				{
					DURIN_ERROR("Requested host startup failed: {}",
						StartupError.empty() ? EngineLoop.GetStartupError() : StartupError);
					ProcessResult = 1;
					RequestEngineExit();
				}
				if (IsEngineExitRequested() || StartupState != EHostStartupState::Ready
					|| EngineLoop.GetCompletedRunningTicks() == BeforeTick) continue;
				if (!RunningTickBaseline) RunningTickBaseline = BeforeTick;
				const uint64 CompletedTicks = EngineLoop.GetCompletedRunningTicks() - *RunningTickBaseline;
				if (HasPendingStartupCommand())
				{
					const auto Result = DispatchStartupCommand(true);
					if (!Result)
					{
						ProcessResult = 2;
						DURIN_ERROR("{}", Result.error().ToString());
						RequestEngineExit();
					}
					else if (Result->has_value())
					{
						ProcessResult = **Result;
						RequestEngineExit();
					}
				}
				if (!IsEngineExitRequested() && Automation.ExitAfterTicks
					&& CompletedTicks >= *Automation.ExitAfterTicks)
				{
					DURIN_INFO("Engine exit requested: automated | completed ticks={}", CompletedTicks);
					RequestEngineExit();
				}
			}

			if (bAutomated && !RunningTickBaseline && ProcessResult == 0) return 1;
			return ProcessResult;
		}
	}

	auto RunApplicationProcess(int ArgumentCount, char** Arguments) -> int
	{
		InitializeProcessCrashContext(
			DURIN_RUNTIME_VARIANT, DURIN_BUILD_TYPE_STRING, GetEngineVersionString());
		if (!InstallProcessCrashHandler()) return 1;
		FProcessCrashHandlerGuard CrashHandlerGuard;
		DURIN_PROFILE_CPU_ZONE_NAMED("Startup.Process");
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::ProcessEntry);

		std::vector<std::string_view> ArgumentViews;
		ArgumentViews.reserve(ArgumentCount > 1 ? static_cast<size_t>(ArgumentCount - 1) : 0);
		for (int Index = 1; Index < ArgumentCount; ++Index)
			ArgumentViews.emplace_back(Arguments[Index]);
		FLaunchArgumentResult Parsed = ParseLaunchArguments(ArgumentViews);
		if (!Parsed)
		{
			WriteArgumentError(*Parsed.Error);
			return Parsed.Error->ExitCode;
		}
		FLaunchRequest Request = std::move(*Parsed.Request);
        // Publish the path mode before profiling, logging, configuration or storage consumers.
        if (!DURIN_WITH_EDITOR)
        {
            if (Request.Host.bSourceGame)
            {
                const auto Engine=std::filesystem::u8path(*Request.Host.EngineRoot);
                const auto Project=std::filesystem::u8path(*Request.Host.ProjectFile);
                if (!Engine.is_absolute() || !Project.is_absolute() || !std::filesystem::is_regular_file(Engine/"Engine.dproject")
                    || !std::filesystem::is_regular_file(Project))
                { std::fprintf(stderr,"Durin: invalid explicit source Game roots.\n"); return 2; }
                FRuntimePathContext Context;
                Context.Bindings["Engine"]=std::filesystem::canonical(Engine).generic_string()+"/";
                Context.Bindings["Root"]=std::filesystem::canonical(Engine).parent_path().generic_string()+"/";
                if (Request.Host.CookRoot)
                {
                    const auto Cook=std::filesystem::u8path(*Request.Host.CookRoot);
                    if (!Cook.is_absolute() || !std::filesystem::is_regular_file(Cook/"CookManifest.bin"))
                    { std::fprintf(stderr,"Durin: --cook-root requires an absolute committed Cook directory.\n"); return 2; }
                    Context.Bindings["Cook"]=std::filesystem::canonical(Cook).generic_string()+"/";
                }
                if (!PublishRuntimePathContext(std::move(Context))) return 2;
            }
            else
            {
                if (Request.Host.ProjectFile || Request.Host.bOpenProjectBrowser)
                { std::fprintf(stderr,"Durin: source Game requires --source-game --engine-root and --project.\n"); return 2; }
                const auto Executable=std::filesystem::u8path(FPlatformProcess::ExecutablePath());
                const auto Manifest=Request.Host.RuntimeManifest ? std::filesystem::u8path(*Request.Host.RuntimeManifest)
                    : Executable.parent_path()/"../../Runtime.json";
                auto Context=ReadRuntimePathContext(Manifest,Executable,true,
                    Request.Host.UserDataRoot ? std::filesystem::u8path(*Request.Host.UserDataRoot) : std::filesystem::path{});
                if (!Context) { std::fprintf(stderr,"Durin: %s\n",Context.error().c_str()); return 2; }
                if (Request.Host.LegacyUserConfig)
                {
                    const auto Legacy=std::filesystem::u8path(*Request.Host.LegacyUserConfig);
                    if (!Legacy.is_absolute() || !std::filesystem::is_regular_file(Legacy))
                    { std::fprintf(stderr,"Durin: migration requires an explicit existing user config.\n"); return 2; }
                    Context->Bindings["LegacyUserConfig"]=std::filesystem::canonical(Legacy).generic_string();
                }
                if (!PublishRuntimePathContext(std::move(*Context))) return 2;
            }
        }
        else if (Request.Host.bSourceGame || Request.Host.RuntimeManifest || Request.Host.UserDataRoot || Request.Host.LegacyUserConfig)
        { std::fprintf(stderr,"Durin: Game path options cannot select an Editor host.\n"); return 2; }
        Profiling::FProcessSession ProfilingSession;
		Profiling::ConfigureStartupDiagnostics(Request.bStartupDiagnostics);

		FLaunchCrashTestRequest& CrashTest = Request.CrashTest;
		ConfigureProcessCrashTestOptions(
			CrashTest.bDisableNativeCrashDump,
			CrashTest.bForceNativeCrashCollision,
			CrashTest.bFaultNativeCrashWriter);
		if (CrashTest.NativeCrashSavedRoot
			&& !PublishProcessCrashRoot(*CrashTest.NativeCrashSavedRoot, true))
		{
			std::fprintf(stderr, "Durin: --native-crash-saved could not publish the requested crash root.\n");
			return 1;
		}
		if (CrashTest.NativeCrashFixture)
		{
			if (RunProcessCrashFixture(*CrashTest.NativeCrashFixture)) return 1;
			std::fprintf(stderr, "Durin: native crash fixture was not supported by this platform.\n");
			return 2;
		}

		if (Request.ProcessCoordination.WaitForProcessId
			&& !FPlatformProcess::WaitForProcessExit(
				*Request.ProcessCoordination.WaitForProcessId))
		{
			std::fprintf(stderr, "Durin: --wait-for-process could not wait for the requested process.\n");
			return 1;
		}

		FLaunchStartupCommandRequest& StartupCommand = Request.Automation.StartupCommand;
		if (StartupCommand.Name)
		{
			if (const auto Result = ConfigureStartupCommand(
					std::move(*StartupCommand.Name), std::move(StartupCommand.Arguments)); !Result)
			{
				std::fprintf(stderr, "Durin: --startup-command could not be configured: %s\n",
					Result.error().ToString().c_str());
				return 2;
			}
		}

		FEngineLoop EngineLoop;
		Request.Host.bRecordInteractiveHistory = !Request.Automation.ExitAfterTicks && !StartupCommand.Name;
		const bool bInitialized = EngineLoop.PreInit(Request.Host) && EngineLoop.Init();
		int ProcessResult = bInitialized ? RunEngineFrames(EngineLoop, Request.Automation)
			: (EngineLoop.WasInitializationCancelled() ? 0 : 1);
		EngineLoop.Exit();
		if (bInitialized)
		{
			if (const auto Relaunch = LaunchPendingEditorRelaunch(Request.ProcessCoordination.RelaunchRequestFile); !Relaunch)
			{
				DURIN_ERROR("Failed to relaunch editor: {}", Relaunch.error().ToString());
				ProcessResult = 1;
			}
		}
		if (EngineLoop.HasLoggerStarted()) LoggerShutdown();
		return ProcessResult;
	}
}
