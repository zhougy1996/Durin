#include "Editor/EditorWindowPresentation.h"

#include "Application/MonaApplication.h"
#include "Application/GenericApplication.h"
#include "Window/GenericWindow.h"
#include "EditorStyle.h"
#include "Widgets/MWindow.h"
#include "Project/Project.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderMapPreparation.h"

namespace Durin
{
	auto FitEditorWindow(FVector2f Origin, FVector2f WorkSize, float Scale,
		FVector2f Desired, FVector2f Minimum) -> FEditorWindowPlacement
	{
		// Leave room for system decorations on all sides, including above the client.
		const auto Available = WorkSize / Scale - FVector2f(64, 88);
		const FVector2f Limit{std::max(1.f, Available.x), std::max(1.f, Available.y)};
		Minimum = {std::min(Minimum.x, Limit.x), std::min(Minimum.y, Limit.y)};
		const FVector2f Size{std::clamp(Desired.x, Minimum.x, Limit.x), std::clamp(Desired.y, Minimum.y, Limit.y)};
		return {Origin + (WorkSize - Size * Scale) * .5f, Size, Minimum};
	}

	auto MountEditorWindow(const std::shared_ptr<MWindow>& Panel,
		const std::shared_ptr<MWidget>& Content, FVector2f Desired, FVector2f Minimum) -> bool
	{
		if (!Mona::FMonaApplication::IsInitialized()) return false;
		auto& App = Mona::FMonaApplication::Get();
		const auto Monitors = EnumerateMonitors();
		if (Monitors.empty()) return false;
		auto Monitor = Monitors.begin();
		if (auto Focus = App.GetFocusedWindow())
		{
			const auto Center = FVector2f(Focus->GetWindowPosition()) + FVector2f(Focus->GetWindowSize()) * .5f;
			auto Found = std::ranges::find_if(Monitors, [&](const FMonitorInfo& Info) {
				const auto Point = Center - FVector2f(Info.MainPosition);
				return Point.x >= 0 && Point.y >= 0 && Point.x < Info.MainSize.x && Point.y < Info.MainSize.y;
			});
			if (Found != Monitors.end()) Monitor = Found;
		}
		float Scale = 1;
#if defined(_WIN32)
		Scale = Monitor->DpiScale;
#endif
		const auto Placement = FitEditorWindow(FVector2f(Monitor->WorkPosition), FVector2f(Monitor->WorkSize),
			Scale, Desired, Minimum);
		Panel->SetMinimumClientSize(Placement.Minimum);
		Panel->ReshapeWindow(Placement.Origin, Placement.Size);
		if (!App.AddNativeWindow(Panel, PrepareEditorSurfaceShaders, false)) return false;
		// GLFW may have created the hidden window on a display with another scale.
		Panel->ReshapeWindow(Placement.Origin, Placement.Size * Scale);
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
