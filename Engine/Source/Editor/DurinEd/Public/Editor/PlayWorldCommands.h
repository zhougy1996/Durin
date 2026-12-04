#pragma once

#include "CoreMinimal.h"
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

	// Shared PIE actions for a toolbar and its focused workspace's shortcuts.
	class FPlayWorldCommands
	{
	public:
		// Complete the request with workspace state. Returning false cancels Start.
		using FPrepareRequest = std::function<bool(FPlayRequest&)>;
		using FReportError = std::function<void(std::string)>;

		DURINED_API FPlayWorldCommands(DEditorEngine& InEditor, FPrepareRequest InPrepareRequest, FReportError InReportError);
		auto GetOptions() -> FPlayWorldOptions& { return Options; }
		DURINED_API auto Start() -> bool;
		DURINED_API auto Stop() -> void;
		DURINED_API auto TogglePause() -> void;
		DURINED_API auto Step() -> void;
		DURINED_API auto IsRuntimePhysicsEnabled() const -> bool;
		DURINED_API auto SetRuntimePhysicsEnabled(bool bEnabled) -> void;
		DURINED_API auto ProcessShortcuts() -> void;

	private:
		auto Start(const FPlayWorldOptions& StartOptions) -> bool;

		DEditorEngine& Editor;
		FPrepareRequest PrepareRequest;
		FReportError ReportError;
		FPlayWorldOptions Options;
	};
}
