#pragma once

#include "Framework/Commands/UICommandList.h"
#include "Editor/PlayWorldCommands.h"

namespace Durin
{
	// Session commands never capture a toolkit or expose Start to the game window.
	struct FGlobalPlayWorldActions
	{
		FGlobalPlayWorldActions(DEditorEngine& Editor, const FPlayWorldBindings* Workspace);
		FInputBindingManager Defaults;
		FPlayWorldBindings Bindings;
		FUICommandList Actions;
	};
}
