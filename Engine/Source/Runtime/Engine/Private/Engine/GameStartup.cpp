#include "Engine/GameEngine.h"

#include "CoreGlobals.h"
#include "Engine/MapChange.h"
#include "Engine/ProjectGameSettings.h"

namespace Durin
{
	auto DGameEngine::Start() -> bool
	{
		const auto IsCanceled = [this] { return bShutdownRequested || IsEngineExitRequested(); };
		if (IsCanceled()) return false;
		StartupState = EHostStartupState::Pending;
		const auto DefaultLevel = GetGameMapsSettings().GameDefaultMap;
		if (!DefaultLevel) return FailStartup(DefaultLevel.error());

		const auto Project = InitializeProject();
		if (IsCanceled()) return false;
		if (!Project) return FailStartup(Project.error());

		if (DefaultLevel->IsValid())
		{
			if (!OpenLevel({.Path = FSoftObjectPath(*DefaultLevel), .bStartPlay = true,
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
