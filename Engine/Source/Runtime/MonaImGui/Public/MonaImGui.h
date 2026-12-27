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
		// Explicit debug hosts only. Start after Mona rendering on the game thread.
		// Keep the platform handler and application alive through Shutdown().
		MONAIMGUI_API auto Initialize() -> void;
		// Safe before initialization. Call before Mona and rendering services stop.
		MONAIMGUI_API auto Shutdown() -> void;

		// The owning host brackets its immediate drawing after initialization.
		MONAIMGUI_API auto NewFrame() -> void;
		MONAIMGUI_API auto Render() -> void;

		MONAIMGUI_API auto BindMainViewportToWindow(const std::shared_ptr<MWindow>& Window) -> bool;
		// Returns the medium-weight Latin UI font, or the default font when the
		// authored font asset could not be loaded.
		MONAIMGUI_API auto GetMediumUIFont() -> ImFont*;
	} // namespace MonaImGui
} // namespace Durin
