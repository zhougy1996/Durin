#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class DEditorActorSubsystem;
	class DAssetEditorSubsystem;
	class DLevel;
}

namespace Durin::LevelEditor
{
	class FLevelEditorSelectionSet;
	class FComponentElementSelection;
	class DEdMode;

	class ILevelEditor
	{
	public:
		virtual ~ILevelEditor() = default;
		// The selection is available while the level workspace is open.
		virtual auto GetSelectionSet() const -> const FLevelEditorSelectionSet* = 0;
		virtual auto GetMutableSelectionSet() -> FLevelEditorSelectionSet* = 0;
		virtual auto GetElementSelection() const -> const FComponentElementSelection* = 0;
		virtual auto GetMutableElementSelection() -> FComponentElementSelection* = 0;
		virtual auto GetLevel() const -> DLevel* = 0;
		virtual auto IsReadOnly() const -> bool = 0;
		virtual auto GetAssetEditorSubsystem() const -> DAssetEditorSubsystem* = 0;
		virtual auto GetActorEditor() const -> DEditorActorSubsystem* = 0;
		virtual auto ActivateViewportEditMode(std::string_view Id) -> bool = 0;
		virtual void EndModeTransform(const DEdMode& Mode, bool bDeactivating) = 0;
		virtual auto CancelViewportTransform() -> bool = 0;
		virtual auto ReportEditError(std::string Message) -> void = 0;
	};
}
