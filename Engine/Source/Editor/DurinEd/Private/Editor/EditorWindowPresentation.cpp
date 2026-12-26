#include "Editor/EditorWindowPresentation.h"

#include "Application/MonaApplication.h"
#include "EditorStyle.h"
#include "Widgets/MWindow.h"
#include "Project/Project.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderMapPreparation.h"

namespace Durin
{
	auto MountEditorWindow(const std::shared_ptr<MWindow>& Panel,
		const std::shared_ptr<MWidget>& Content) -> bool
	{
		if (!Mona::FMonaApplication::IsInitialized()) return false;
		auto& App = Mona::FMonaApplication::Get();
		if (!App.AddNativeWindow(Panel, PrepareEditorSurfaceShaders, false)) return false;
		if (App.SetSurfaceStyleSource(Panel, FEditorStyle::Get().GetSource()) && Panel->SetContent(Content))
			return true;
		Panel->RequestDestroyWindow();
		return false;
	}

	auto UseRetainedEditorRoot() -> bool
	{
#if defined(_WIN32)
		static const bool Enabled = [] {
			if (!HasCurrentProject()) return false;
			if (const char* Legacy = std::getenv("DURIN_FORCE_IMGUI"); Legacy && std::string_view(Legacy) == "1") return false;
			const char* Mode = std::getenv("DURIN_MONA_WORKSPACE");
			return !Mode || std::string_view(Mode) == "1";
		}();
		return Enabled;
#else
		return false;
#endif
	}

	auto PrepareEditorSurfaceShaders(FShaderMapBase& Map, std::span<const FShaderType* const> Types) -> bool
	{
		return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(GetRuntimeShaderTarget())));
	}
}
