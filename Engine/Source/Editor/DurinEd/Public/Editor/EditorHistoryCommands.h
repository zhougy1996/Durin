#pragma once

#include "Framework/Commands/UICommandList.h"

namespace Durin
{
	// The workspace owns the bindings. Child panels inherit them after local input handling.
	struct FEditorHistoryCommands
	{
		FInputBindingManager Bindings;
		std::shared_ptr<const FUICommandInfo> Undo, Redo, Save;
		std::shared_ptr<FUICommandList> Actions;

		FEditorHistoryCommands(FUIAction InUndo, FUIAction InRedo, FUIAction InSave = {},
			std::weak_ptr<const FUICommandList> Application = {}, FUICommandList::FCapture Capture = {})
			: Actions(std::make_shared<FUICommandList>(std::move(Application), std::move(Capture)))
		{
			Bindings.RegisterContext({"EditorHistory"});
			Undo = Bindings.RegisterCommand("EditorHistory", "Undo", {EKey::Z, EKeyModFlags::Control});
			Redo = Bindings.RegisterCommand("EditorHistory", "Redo", {EKey::Y, EKeyModFlags::Control});
			Actions->MapAction(Undo, std::move(InUndo));
			Actions->MapAction(Redo, std::move(InRedo));
			if (InSave.Execute)
			{
				Save = Bindings.RegisterCommand("EditorHistory", "SaveCurrent", {EKey::S, EKeyModFlags::Control}, "Save Current");
				Actions->MapAction(Save, std::move(InSave));
			}
		}
	};
}
