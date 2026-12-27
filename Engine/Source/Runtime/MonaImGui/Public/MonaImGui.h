#pragma once

#include "CoreMinimal.h"

#include "MonaImGuiAPI.h"
#include "Style/MonaImGuiStyle.h"
#include "Widgets/MonaImGuiWidgets.h"
// ReSharper disable once CppUnusedIncludeDirective
#include "ImGui/ImGuiCommon.h"

namespace Durin
{
	class MWindow;

	namespace MonaImGui
	{
		// Called on the game thread after Mona rendering startup.
		MONAIMGUI_API auto Initialize() -> void;
		// Safe before initialization. Call before Mona and rendering services stop.
		MONAIMGUI_API auto Shutdown() -> void;

		MONAIMGUI_API auto BindMainViewportToWindow(const std::shared_ptr<MWindow>& Window) -> bool;
		// Returns the medium-weight Latin UI font, or the default font when the
		// authored font asset could not be loaded.
		MONAIMGUI_API auto GetMediumUIFont() -> ImFont*;
	} // namespace MonaImGui
} // namespace Durin
