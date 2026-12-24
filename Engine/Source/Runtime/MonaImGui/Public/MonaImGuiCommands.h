#pragma once

#include "Application/MonaInputBindingManager.h"
#include "MonaImGuiAPI.h"

namespace Durin::MonaImGui
{
	MONAIMGUI_API auto IsCommandPressed(const FMonaUICommand& Command) -> bool;
	// ImGui owns the returned label. Consume it before the next shortcut query.
	MONAIMGUI_API auto GetCommandShortcut(const FMonaUICommand& Command) -> const char*;
}
