#pragma once

#include "CoreMinimal.h"

#include "MonaImGuiAPI.h"
#include "Style/MonaImGuiStyle.h"
#include "Widgets/MonaImGuiBottomDrawer.h"
#include "Widgets/MonaImGuiPropertyTable.h"
#include "Widgets/MonaImGuiWidgets.h"
#include "Math/MathFwd.h"
// ReSharper disable once CppUnusedIncludeDirective
#include "ImGui/ImGuiCommon.h"

namespace Durin
{
	class FRHITexture;
	class MWindow;
	enum class EKey : uint16;

	namespace MonaImGui
	{
		// Called on the game thread after Mona rendering startup.
		MONAIMGUI_API auto Initialize() -> bool;
		// Safe before initialization. Call before Mona and rendering services stop.
		MONAIMGUI_API auto Shutdown() -> void;

		MONAIMGUI_API auto GetPressedKeys() -> std::vector<EKey>;
		MONAIMGUI_API auto DrawTexture(const FRHITexture* Texture, const FVector2f& Size) -> void;
		MONAIMGUI_API auto BindMainViewportToWindow(const std::shared_ptr<MWindow>& Window) -> void;
		// Returns the medium-weight Latin UI font, or the default font when the
		// authored font asset could not be loaded.
		MONAIMGUI_API auto GetMediumUIFont() -> ImFont*;
	} // namespace MonaImGui
} // namespace Durin
