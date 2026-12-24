#pragma once

#include "CoreMinimal.h"
#include "Application/MonaInputBindingManager.h"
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
		FMonaUICommand Toggle, NewWindow, Pause, Step;

		explicit FPlayWorldBindings(FMonaInputBindingManager& Manager)
		{
			Manager.RegisterContext({"PlayWorld"});
			Toggle = Manager.RegisterCommand("PlayWorld", "Toggle", {EKey::F5});
			NewWindow = Manager.RegisterCommand("PlayWorld", "NewWindow", {EKey::F5, EKeyModFlags::Control});
			Pause = Manager.RegisterCommand("PlayWorld", "Pause", {EKey::F6});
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
		DURINED_API auto ProcessShortcuts() -> bool;

	private:
		auto Start(const FPlayWorldOptions& StartOptions) -> bool;

		DEditorEngine& Editor;
		FPrepareRequest PrepareRequest;
		FReportError ReportError;
		FPlayWorldOptions Options;
		FPlayWorldBindings Bindings;
	};
}
