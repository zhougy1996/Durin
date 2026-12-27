#include "MonaImGui.h"

#include "Backend/ImGuiMonaImpl.h"
#include "Backend/ImGuiRHIImpl.h"
#include "MonaGlobals.h"
#include "Misc/Paths.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "Widgets/MWindow.h"

namespace Durin::MonaImGui
{
	static auto ShouldRenderMainViewport(ImGuiViewport* Viewport) -> bool
	{
		const auto Host = ImGuiMonaImpl_GetViewportWindow(Viewport);
		const auto Native = Host ? Host->GetNativeWindow() : nullptr;
		return Host && !Host->IsRetainedSurface() && Native && Native->IsVisible() && !Native->IsMinimized();
	}

	auto Initialize() -> void
	{
		requiref(Mona::IsRenderingInitialized() && GDynamicRHI, "Mona rendering must start before MonaImGui.");
		requiref(!GMonaImGuiContext, "MonaImGui is already initialized.");
		GMonaImGuiContext = ImGui::CreateContext();
		ImGui::SetCurrentContext(GMonaImGuiContext);
		static std::string GImGuiIniPath = FPaths::LaunchConfigsDir() + "imgui.ini";
		// ImGui writes its own file and expects the parent directory to exist.
		std::error_code Error;
		std::filesystem::create_directories(FPaths::LaunchConfigsDir(), Error);
		if (Error) DURIN_WARN("Cannot create ImGui settings directory: {}", Error.message());
		ImGui::GetIO().IniFilename = Error ? nullptr : GImGuiIniPath.c_str();

		ImGuiRHIImpl_Init();   // sets RendererHasTextures before InitFonts->Build()
		ImGuiMonaImpl_Init();
	}

	auto Shutdown() -> void
	{
		if (!GMonaImGuiContext) return;
		ImGui::SetCurrentContext(GMonaImGuiContext);

		// Render commands retain non-owning pointers into viewport draw
		// snapshots, render buffers, and texture backend data. Drain all
		// previously accepted work before destroying those owners.
		FlushRenderingCommands();

		ImGui::DestroyPlatformWindows();

		ImGuiMonaImpl_Shutdown();

		ImGuiRHIImpl_Shutdown();
		GMonaImGuiContext = nullptr;
		ImGui::DestroyContext();
	}

	auto NewFrame() -> void
	{
		check(GMonaImGuiContext);
		ImGui::SetCurrentContext(GMonaImGuiContext);

		ImGuiMonaImpl_NewFrame();
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.NewFrame");
			ImGui::NewFrame();
		}
	}

	auto Render() -> void
	{
		check(GMonaImGuiContext);
		ImGui::SetCurrentContext(GMonaImGuiContext);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.FinalizeDrawData");
			ImGui::Render();
		}

		ImGuiIO& IO = ImGui::GetIO();

		if (auto* MainViewport = ImGui::GetMainViewport(); MainViewport && ShouldRenderMainViewport(MainViewport))
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.SubmitMainViewport");
			ImGuiRHIImpl_RenderMainViewport(MainViewport);
		}

		if ((IO.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0)
		{
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.UpdatePlatformWindows");
				ImGui::UpdatePlatformWindows();
			}
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.SubmitPlatformWindows");
				ImGui::RenderPlatformWindowsDefault();
			}
		}
	}

	auto BindMainViewportToWindow(const std::shared_ptr<MWindow>& Window) -> bool
	{
		if (!GMonaImGuiContext || !Window || Window->IsRetainedSurface()) return false;
		auto* Viewport = ImGuiMonaImpl_BindMainViewport(Window);
		if (!Viewport) return false;
		Window->SetTitleBarDarkMode(GetColorTheme() == EColorTheme::Dark);
		ImGuiRHIImpl_EnsureMainViewportData(Viewport);
		return true;
	}

}
