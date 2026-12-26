#include "ApplicationProcess.h"
#include "Misc/FilePath.h"

#include "CoreGlobals.h"
#include "Diagnostics/ProcessCrashContext.h"
#include "EngineLoop.h"
#include "Engine/Engine.h"
#include "Asset/CookedAsset.h"
#if DURIN_WITH_EDITOR
	#include "Editor/EditorEngine.h"
#else
	#include "Client/SceneViewport.h"
	#include "Engine/MapChange.h"
#endif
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

		auto RunEngineFrames(FEngineLoop& EngineLoop) -> int
		{
			while (!IsEngineExitRequested())
			{
				EngineLoop.Tick();
#if !DURIN_WITH_EDITOR
				if (GEngine->GetStartupState() == EHostStartupState::Failed) return 1;
#endif
			}
			return 0;
		}

#if !DURIN_WITH_EDITOR
		auto QueryGameAutomationStartup(const std::optional<FMapChangeProgress>& InitialMap,
			std::string& OutError) -> EHostStartupState
		{
			const auto State = GEngine->GetStartupState();
			if (State == EHostStartupState::Failed) OutError = GEngine->GetStartupError();
			if (State != EHostStartupState::Ready) return State;

			if (!InitialMap) return EHostStartupState::Ready;
			if (GEngine->GetSceneGeneration() != InitialMap->Id)
			{
				OutError = "The initial game scene was replaced before presentation.";
				return EHostStartupState::Failed;
			}
			const auto& Viewport = GEngine->GetMainSceneViewport();
			if (!Viewport)
			{
				OutError = "The game scene viewport is unavailable.";
				return EHostStartupState::Failed;
			}
			const auto Presentation = Viewport->QueryPresentation(InitialMap->Id);
			if (Presentation == EScenePresentationState::Presented) return EHostStartupState::Ready;
			if (Presentation == EScenePresentationState::Pending) return EHostStartupState::Pending;
			OutError = "The committed game scene could not render for presentation.";
			return EHostStartupState::Failed;
		}
#endif

		auto RunAutomatedFrames(FEngineLoop& EngineLoop, const FLaunchAutomationRequest& Automation) -> int
		{
#if !DURIN_WITH_EDITOR
			// Simulation can request another map before the first presentation.
			const auto InitialMap = GEngine->GetMapChangeProgress();
#endif
			uint64 CompletedTicks = 0;
			while (!IsEngineExitRequested())
			{
				const bool bTicked = EngineLoop.Tick();
				if (IsEngineExitRequested()) break;
				if (!CompletedTicks)
				{
					std::string Error;
#if DURIN_WITH_EDITOR
					const auto State = GEditor->QueryAutomationStartup(Error);
#else
					const auto State = QueryGameAutomationStartup(InitialMap, Error);
#endif
					if (State == EHostStartupState::Pending) continue;
					if (State == EHostStartupState::Failed)
					{
						DURIN_ERROR("Requested host startup failed: {}", Error);
						return 1;
					}
				}
				if (!bTicked) continue;
				++CompletedTicks;
				if (HasPendingStartupCommand())
				{
					const auto Result = DispatchStartupCommand(true);
					if (!Result)
					{
						DURIN_ERROR("{}", Result.error().ToString());
						return 2;
					}
					if (Result->has_value()) return **Result;
				}
				if (!IsEngineExitRequested() && Automation.ExitAfterTicks && CompletedTicks >= *Automation.ExitAfterTicks)
				{
					DURIN_INFO("Engine exit requested: automated | completed ticks={}", CompletedTicks);
					return 0;
				}
			}
			return CompletedTicks ? 0 : 1;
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
                const auto Engine=FilePathFromUtf8(*Request.Host.EngineRoot);
                const auto Project=FilePathFromUtf8(*Request.Host.ProjectFile);
                if (!Engine.is_absolute() || !Project.is_absolute() || !std::filesystem::is_regular_file(Engine/"Engine.dproject")
                    || !std::filesystem::is_regular_file(Project))
                { std::fprintf(stderr,"Durin: invalid explicit source Game roots.\n"); return 2; }
                FRuntimePathContext Context;
                Context.Bindings["Engine"]=std::filesystem::canonical(Engine).generic_string()+"/";
                Context.Bindings["Root"]=std::filesystem::canonical(Engine).parent_path().generic_string()+"/";
                if (Request.Host.CookRoot)
                {
                    const auto Cook=FilePathFromUtf8(*Request.Host.CookRoot);
                    if (!Cook.is_absolute() || !std::filesystem::is_regular_file(Cook/"CookManifest.bin"))
                    { std::fprintf(stderr,"Durin: --cook-root requires an absolute committed Cook directory.\n"); return 2; }
                    const auto Workspace=std::filesystem::canonical(Cook);
                    Context.Bindings["CookWorkspace"]=Workspace.generic_string();
                    Context.Bindings["Cook"]=CookLayout::ContentRoot(Workspace,ECookLayout::Workspace).generic_string()+"/";
                }
                if (!PublishRuntimePathContext(std::move(Context))) return 2;
            }
            else
            {
                if (Request.Host.ProjectFile || Request.Host.bOpenProjectBrowser)
                { std::fprintf(stderr,"Durin: source Game requires --source-game --engine-root and --project.\n"); return 2; }
                const auto Executable=FilePathFromUtf8(FPlatformProcess::ExecutablePath());
                const auto Manifest=Request.Host.RuntimeManifest ? FilePathFromUtf8(*Request.Host.RuntimeManifest)
                    : Executable.parent_path()/"../../Runtime.json";
                auto Context=ReadRuntimePathContext(Manifest,Executable,true,
                    Request.Host.UserDataRoot ? FilePathFromUtf8(*Request.Host.UserDataRoot) : std::filesystem::path{});
                if (!Context) { std::fprintf(stderr,"Durin: %s\n",Context.error().c_str()); return 2; }
                if (!PublishRuntimePathContext(std::move(*Context))) return 2;
            }
        }
        else if (Request.Host.bSourceGame || Request.Host.RuntimeManifest || Request.Host.UserDataRoot)
        { std::fprintf(stderr,"Durin: Game path options cannot select an Editor host.\n"); return 2; }
        Profiling::FProcessSession ProfilingSession;
		Profiling::ConfigureStartupDiagnostics(Request.bStartupDiagnostics);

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
		const bool bAutomated = Request.Automation.ExitAfterTicks || StartupCommand.Name;
		Request.Host.bRecordInteractiveHistory = !bAutomated;
		const bool bInitialized = EngineLoop.PreInit(Request.Host) && EngineLoop.Init();
		int ProcessResult = 1;
		if (bInitialized)
			ProcessResult = bAutomated ? RunAutomatedFrames(EngineLoop, Request.Automation) : RunEngineFrames(EngineLoop);
		EngineLoop.Exit();
#if DURIN_WITH_EDITOR
		ReleaseProjectEditOwnership();
#endif
		if (bInitialized)
		{
			if (const auto Relaunch = LaunchPendingEditorRelaunch(Request.ProcessCoordination.RelaunchRequestFile); !Relaunch)
			{
				DURIN_ERROR("Failed to relaunch editor: {}", Relaunch.error().ToString());
				ProcessResult = 1;
			}
		}
		LoggerShutdown();
		return ProcessResult;
	}
}
