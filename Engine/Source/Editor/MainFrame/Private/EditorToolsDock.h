#pragma once

#include "CoreMinimal.h"
#include "ImGui/ImGuiCommon.h"
#include "ThirdParty/ImGui/imgui_internal.h"

namespace Durin::MainFrame::EditorToolsDock
{
	// Preserve the host identity stored in existing editor settings.
	inline auto Id() -> ImGuiID { return ImHashStr("Durin.DockSpace.EditorHost.v3"); }

	inline auto WindowClass() -> ImGuiWindowClass
	{
		ImGuiWindowClass Class;
		Class.ClassId = ImHashStr("Durin.DockClass.EditorRoot");
		Class.DockingAllowUnclassed = false;
		return Class;
	}

	inline auto Submit(ImVec2 Size) -> void
	{
		const auto Class = WindowClass();
		ImGui::DockSpace(Id(), Size, ImGuiDockNodeFlags_NoWindowMenuButton, &Class);
	}
}
