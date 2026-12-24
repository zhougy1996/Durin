#include "Panels/MonaPanelWindow.h"

#include "Mona.h"
#include "MonaImGui.h"
#include "Viewport/ViewportClosePolicy.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderMapPreparation.h"

namespace Durin::LevelEditor
{
	auto CreateMonaPanelWindow(const std::string& Title, FVector2f Size) -> std::shared_ptr<MWindow>
	{
		auto Owner = MonaImGui::GetWindowForViewport(ImGui::GetMainViewport()->ID);
		auto Panel = std::make_shared<MWindow>();
		Panel->SetTitle(Title);
		Panel->ReshapeWindow({180, 140}, Size);
		if (!Owner || !Mona::FMonaApplication::Get().AddNativeWindow(Panel,
			[](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
				return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types,
					FShaderCompileOptions(GetRuntimeShaderTarget())));
			})) return {};
		Owner->AddChildWindow(Panel);
		return Panel;
	}
}
