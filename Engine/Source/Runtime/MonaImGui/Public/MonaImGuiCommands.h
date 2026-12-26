#pragma once

#include "Application/MonaUICommandList.h"
#include "MonaImGuiAPI.h"

namespace Durin::MonaImGui
{
	MONAIMGUI_API auto IsCommandPressed(const FMonaUICommand& Command) -> bool;
	MONAIMGUI_API auto HasCommandFocus() -> bool;
	MONAIMGUI_API auto RouteCommands(const FMonaUICommandList& List) -> EMonaCommandResult;
	MONAIMGUI_API auto CommandMenuItem(const char* Label, const FMonaUICommandList& List,
		const FMonaUICommand& Command, const FMonaUICommandList::FGuard& Current = {}, bool bSelected = false) -> void;
	// ImGui owns the returned label. Consume it before the next shortcut query.
	MONAIMGUI_API auto GetCommandShortcut(const FMonaUICommand& Command) -> const char*;
}
