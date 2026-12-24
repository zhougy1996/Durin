#pragma once

#include "Application/MonaUICommandList.h"

namespace Durin
{
	// The workspace owns the bindings. Child panels inherit them after local input handling.
	struct FEditorHistoryCommands
	{
		FMonaInputBindingManager Bindings;
		FMonaUICommand Undo, Redo;
		std::shared_ptr<FMonaUICommandList> Actions = std::make_shared<FMonaUICommandList>();

		FEditorHistoryCommands(FMonaUIAction InUndo, FMonaUIAction InRedo)
		{
			Bindings.RegisterContext({"EditorHistory"});
			Undo = Bindings.RegisterCommand("EditorHistory", "Undo", {EKey::Z, EKeyModFlags::Control});
			Redo = Bindings.RegisterCommand("EditorHistory", "Redo", {EKey::Y, EKeyModFlags::Control});
			Actions->MapAction(Undo, std::move(InUndo));
			Actions->MapAction(Redo, std::move(InRedo));
		}
	};
}
