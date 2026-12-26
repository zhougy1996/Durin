#pragma once

#include "Application/MonaUICommandList.h"

namespace Durin
{
	// The workspace owns the bindings. Child panels inherit them after local input handling.
	struct FEditorHistoryCommands
	{
		FMonaInputBindingManager Bindings;
		FMonaUICommand Undo, Redo, Save;
		std::shared_ptr<FMonaUICommandList> Actions;

		FEditorHistoryCommands(FMonaUIAction InUndo, FMonaUIAction InRedo, FMonaUIAction InSave = {},
			std::weak_ptr<const FMonaUICommandList> Application = {}, FMonaUICommandList::FCapture Capture = {})
			: Actions(std::make_shared<FMonaUICommandList>(std::move(Application), std::move(Capture)))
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
