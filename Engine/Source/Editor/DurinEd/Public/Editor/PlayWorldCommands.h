#pragma once

#include "CoreMinimal.h"
#include "Framework/Commands/UICommandList.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class DEditorEngine;
	enum class EPlayStartLocation : uint8;
	enum class EPlayDestination : uint8;
	struct FPlayRequest;

	struct FPlayWorldOptions
	{
		EPlayStartLocation StartLocation;
		EPlayDestination Destination;
		bool bSimulatePhysics = true;
	};

	// Register before descendant editor contexts so workspace play shortcuts cannot collide with them.
	struct FPlayWorldBindings
	{
		std::shared_ptr<const FUICommandInfo> Toggle, NewWindow, Pause, Step;

		explicit FPlayWorldBindings(FInputBindingManager& Manager)
		{
			Manager.RegisterContext({"PlayWorld"});
			Toggle = Manager.RegisterCommand("PlayWorld", "Toggle", {EKey::F5}, "Play", "Stop");
			NewWindow = Manager.RegisterCommand("PlayWorld", "NewWindow", {EKey::F5, EKeyModFlags::Control}, "Play in New Window", "Stop");
			Pause = Manager.RegisterCommand("PlayWorld", "Pause", {EKey::F6}, "Pause", "Resume");
			Step = Manager.RegisterCommand("PlayWorld", "Step", {EKey::F7});
		}
	};

	// Shared PIE actions for a toolbar and its focused workspace's shortcuts.
	class FPlayWorldCommands
	{
	public:
		// Complete the request with workspace state. Returning false cancels Start.
		using FPrepareRequest = std::function<bool(FPlayRequest&)>;
		using FReportError = std::function<void(std::string)>;

		DURINED_API FPlayWorldCommands(DEditorEngine& InEditor, const FPlayWorldBindings& InBindings,
			FPrepareRequest InPrepareRequest, FReportError InReportError);
		auto GetOptions() -> FPlayWorldOptions& { return Options; }
		DURINED_API auto Start() -> bool;
		DURINED_API auto Stop() -> void;
		DURINED_API auto TogglePause() -> void;
		DURINED_API auto Step() -> void;
		DURINED_API auto IsRuntimePhysicsEnabled() const -> bool;
		DURINED_API auto SetRuntimePhysicsEnabled(bool bEnabled) -> void;
		DURINED_API auto GetBindings() const -> FPlayWorldBindings;
		DURINED_API auto Bind(const std::shared_ptr<FUICommandList>& Workspace,
			std::function<bool()> CanRoute = {}) -> void;
		DURINED_API ~FPlayWorldCommands();
		FPlayWorldCommands(const FPlayWorldCommands&) = delete;
		auto operator=(const FPlayWorldCommands&) -> FPlayWorldCommands& = delete;
		using FControl = std::shared_ptr<const FUICommandInfo> FPlayWorldBindings::*;
		auto CanInvoke(FControl Control) const -> bool { return Actions && Actions->CanExecuteAction(Bindings.*Control); }
		auto Invoke(FControl Control) const -> bool { return Actions && Actions->TryExecuteAction(Bindings.*Control); }

	private:
		auto Start(const FPlayWorldOptions& StartOptions) -> bool;

		DEditorEngine& Editor;
		FPrepareRequest PrepareRequest;
		FReportError ReportError;
		FPlayWorldOptions Options;
		FPlayWorldBindings Bindings;
		std::shared_ptr<FUICommandList> Actions;
		std::vector<std::shared_ptr<const FUICommandInfo>> Mapped;
	};
}
