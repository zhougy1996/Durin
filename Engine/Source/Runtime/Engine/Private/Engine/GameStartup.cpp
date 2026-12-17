#include "Engine/GameEngine.h"

#include "CoreGlobals.h"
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
		StartupState = EHostStartupState::Pending;
		FPackagePath DefaultLevel;
		if (HasCurrentProject())
		{
			const auto& Settings = GetGameSettings();
			if (!Settings.Result) return FailStartup(Settings.Result.Message);
			const auto& Map = GetGameMapsSettings().GameDefaultMap;
			if (!Map) return FailStartup(Map.error());
			DefaultLevel = *Map;
			if (!DefaultLevel.IsValid())
			{
				const auto Mode = ResolveNativeGameMode(Settings);
				if (!Mode) return FailStartup(Mode.Result.Message);
			}
			else if (!Settings.NativeModule.IsNone() && !FModuleManager::Get().LoadModule(Settings.NativeModule))
				return FailStartup(std::format("Could not load native gameplay module '{}'.", Settings.NativeModule.ToString()));
		}
		if (IsCanceled()) return false;
		if (!IProjectManager::Get().LoadModulesForProject(ELoadingPhase::EngineReady, IsCanceled))
			return FailStartup(IProjectManager::Get().GetLastError());
		if (IsCanceled()) return false;
		if (const auto Content = InitializeProjectContent(); !Content) return FailStartup(Content.error());
		if (IsCanceled()) return false;
		if (DefaultLevel.IsValid())
		{
			if (!OpenLevel({.Path = FSoftObjectPath(DefaultLevel), .bStartPlay = true,
				.OnComplete = [this](const FMapChangeProgress& Progress)
				{
					if (bShutdownRequested || IsEngineExitRequested()) return;
					if (Progress.Phase == EMapChangePhase::Committed) CompleteStartup();
					else FailStartup(Progress.Diagnostic);
				}}))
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
		StartupState = EHostStartupState::Ready;
		StartupError.clear();
		if (const auto Window = GameInputWindow.lock()) RequestGameMouseCapture(Window);
	}
}
