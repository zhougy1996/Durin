#include "Panels/MonaPanelWindow.h"

#include "Mona.h"
#include "MonaImGui.h"
#include "Viewport/ViewportClosePolicy.h"
#include "Editor/EditorWindowPresentation.h"
#include "EditorStyle.h"

namespace Durin::LevelEditor
{
	auto CreateMonaPanelWindow(const std::string& Title, FVector2f Size, std::function<bool()> Activate) -> std::shared_ptr<MWindow>
	{
		auto Owner = MonaImGui::GetWindowForViewport(ImGui::GetMainViewport()->ID);
		auto Panel = std::make_shared<MWindow>();
		Panel->SetActivationHandler(std::move(Activate));
		Panel->SetTitle(Title);
		Panel->ReshapeWindow({180, 140}, Size);
		if (!Owner || !Mona::FMonaApplication::Get().AddNativeWindow(Panel, PrepareEditorSurfaceShaders)) return {};
		Mona::FMonaApplication::Get().SetSurfaceStyleSource(Panel, FEditorStyle::Get().GetSource());
		Owner->AddChildWindow(Panel);
		return Panel;
	}
}
