#include "MonaImGuiBackend.h"

#include "Application/MonaApplication.h"
#include "ImGuiRHIImpl.h"
#include "MonaCoreGlobals.h"
#include "Misc/Paths.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "Widgets/MWindow.h"

namespace Durin::MonaImGui
{
	static auto ShouldRenderMainViewportWithImGui() -> bool
	{
		const auto Host = ImGuiMonaImpl_GetViewportWindow(ImGui::GetMainViewport());
		const auto Native = Host ? Host->GetNativeWindow() : nullptr;
		return Native && Native->IsVisible() && !Native->IsMinimized();
	}

	auto FMonaImGuiBackend::Initialize() -> void
	{
		check(GDynamicRHI);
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

	auto FMonaImGuiBackend::Shutdown() -> void
	{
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

	auto FMonaImGuiBackend::NewFrame() -> void
	{
		ImGui::SetCurrentContext(GMonaImGuiContext);

		ImGuiMonaImpl_NewFrame();
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.NewFrame");
			ImGui::NewFrame();
		}
	}

	auto FMonaImGuiBackend::Render() -> void
	{
		ImGui::SetCurrentContext(GMonaImGuiContext);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.FinalizeDrawData");
			ImGui::Render();
		}

		ImGuiIO& IO = ImGui::GetIO();

		if (ImGuiViewport* MainViewport = ImGui::GetMainViewport())
		{
			if (ShouldRenderMainViewportWithImGui())
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.SubmitMainViewport");
				ImGuiRHIImpl_RenderMainViewport(MainViewport);
			}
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

	auto FMonaImGuiBackend::Get() -> FMonaImGuiBackend&
	{
		check(Mona::GetActiveUIBackend());
		return static_cast<FMonaImGuiBackend&>(*Mona::GetActiveUIBackend());
	}

	auto FMonaImGuiBackend::BindMainViewportToWindow(const std::shared_ptr<MWindow>& Window) -> bool
	{
		ImGuiMonaImpl_BindMainViewport(Window);
		auto* Viewport = ImGui::GetMainViewport();
		if (!Viewport || ImGuiMonaImpl_GetViewportWindow(Viewport) != Window) return false;
		ImGuiRHIImpl_EnsureMainViewportData(Viewport);
		return true;
	}

}
