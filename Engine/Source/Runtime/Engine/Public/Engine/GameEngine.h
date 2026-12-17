#pragma once

#include "CoreMinimal.h"

#include "Engine/Engine.h"

#include "GameEngine.gen.h"

namespace Durin
{
	// Starts project services synchronously and advances the default map through ordinary frames.
	DCLASS(NoClassDefaultObject)
	class DGameEngine : public DEngine
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DGameEngine(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto Init(const FEngineInitContext& Context)
			-> bool override;
		ENGINE_API auto Tick(float DeltaSeconds, bool bIdleMode) -> void override;
		ENGINE_API auto AdvanceStartup() -> void override;
		ENGINE_API auto ShouldDrawStartupScene() const -> bool override;
		auto GetStartupState() const -> EHostStartupState override { return StartupState; }
		ENGINE_API auto BeginDestroy() -> void override;
		ENGINE_API auto RequestGameMouseCapture(const std::shared_ptr<FGenericWindow>& Window) -> bool;
		ENGINE_API auto ReleaseGameMouseCapture() -> void;
		auto GetStartupError() const -> const std::string& override { return StartupError; }
		auto IsGameMouseCaptured() const -> bool { return !CapturedMouseWindow.expired(); }

	protected:
		ENGINE_API auto RequestSubsystemDeinitialization() -> void override;
		auto HandleGameInputWindowFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused) -> void override;
		auto HandleGameInputWindowClose(const std::shared_ptr<FGenericWindow>& Window) -> void override;
		auto HandleGameInputKeyDown(const std::shared_ptr<FGenericWindow>& Window, EKey Key, bool bRepeat) -> bool override;
		auto HandleGameInputMouseDown(const std::shared_ptr<FGenericWindow>& Window, EMouseButton Button) -> bool override;

	private:
		auto StartGame() -> bool;
		auto FailStartup(std::string Error) -> bool;
		auto CompleteStartup() -> void;
		EHostStartupState StartupState = EHostStartupState::Ready;
		std::string StartupError;
		std::weak_ptr<FGenericWindow> CapturedMouseWindow;

		friend struct FGameEngineTestAccess;
	};
}
