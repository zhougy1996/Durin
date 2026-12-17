#include "Engine/GameEngine.h"

#include "CoreGlobals.h"
#include "Engine/GameMapsSettings.h"
#include "Engine/MapChange.h"
#include "Engine/ProjectGameSettings.h"
#include "Interfaces/IProjectManager.h"
#include "Modules/ModuleManager.h"
#include "Project/Project.h"

namespace Durin
{
	auto DGameEngine::StartGame() -> bool
	{
		const auto IsCanceled = [this] { return bShutdownRequested || IsEngineExitRequested(); };
		if (IsCanceled()) return false;
		FPackagePath DefaultLevel;
		if (const FProjectInfo* Project = GetCurrentProject())
		{
			FProjectGameSettings Settings;
			if (const auto Result = FProjectGameSettingsStore::ForProject(*Project).Load(Settings); !Result)
				return FailStartup(Result.Message);
			if (const auto Validation = DGameMapsSettings::ParseGameDefaultMap(Settings, DefaultLevel); !Validation)
				return FailStartup(std::format("Invalid Game.DefaultLevel '{}': {}", Settings.DefaultLevel, ToString(Validation.error())));
			if (!DefaultLevel.IsValid())
			{
				const auto Mode = ResolveNativeGameMode(Settings);
				if (!Mode) return FailStartup(Mode.Result.Message);
			}
			else if (!Settings.NativeModule.empty() && !FModuleManager::Get().LoadModule(FName(Settings.NativeModule)))
				return FailStartup(std::format("Could not load native gameplay module '{}' from {}.", Settings.NativeModule, Settings.SettingsFile));
		}
		if (IsCanceled()) return false;
		if (!IProjectManager::Get().LoadModulesForProject(ELoadingPhase::EngineReady, IsCanceled))
			return FailStartup(IProjectManager::Get().GetLastError());
		if (IsCanceled()) return false;
		if (const auto Content = InitializeProjectContent(); !Content) return FailStartup(Content.error());
		if (IsCanceled()) return false;
		if (DefaultLevel.IsValid())
		{
			if (!OpenLevel({.Path = FSoftObjectPath(DefaultLevel), .bStartPlay = true}))
				return FailStartup("Could not start the default map change.");
		}
		else CompleteStartup();
		return !IsCanceled();
	}

	auto DGameEngine::FailStartup(std::string Error) -> bool
	{
		StartupError = Error.empty() ? "Game startup failed without a diagnostic." : std::move(Error);
		StartupState = EHostStartupState::Failed;
		DURIN_ERROR("Game startup failed: {}", StartupError);
		return false;
	}

	auto DGameEngine::CompleteStartup() -> void
	{
		if (bShutdownRequested || IsEngineExitRequested()) return;
		StartupState = EHostStartupState::Ready;
		StartupError.clear();
		if (const auto Window = GameInputWindow.lock()) RequestGameMouseCapture(Window);
	}
}
