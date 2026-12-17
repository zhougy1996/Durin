#include "MonaImGui.h"

#include "Backend/MonaImGuiBackend.h"
#include "Widgets/MWindow.h"
#include "MonaGlobals.h"
#include "Misc/StartupFailure.h"
#include "MonaCoreGlobals.h"
#include "ViewportClosePolicyPrivate.h"

namespace Durin::MonaImGui
{
	namespace
	{
		std::unique_ptr<FMonaImGuiBackend> Backend;
	}

	auto Initialize() -> void
	{
		requiref(Mona::IsRenderingInitialized(), "Mona rendering must start before MonaImGui.");
		requiref(!Backend && !Mona::GetActiveUIBackend(), "A UI backend is already installed.");
		Backend = std::make_unique<FMonaImGuiBackend>();
		Backend->Initialize();
		if (!Mona::RegisterUIBackend(*Backend))
			ExitOnStartupFailure("MonaImGui", "Could not register the UI backend.");
	}

	auto Shutdown() -> void
	{
		ResetViewportClosePolicies();
		if (!Backend) return;
		try
		{
			Backend->Shutdown();
		}
		catch (...)
		{
			Mona::UnregisterUIBackend(*Backend);
			Backend.reset();
			throw;
		}
		if (!Mona::UnregisterUIBackend(*Backend))
			throw std::runtime_error("MonaImGui no longer owns the active UI backend.");
		Backend.reset();
	}

	auto DrawTexture(const FRHITexture* Texture, const FVector2f& Size) -> void
	{
		ImGui::Image(reinterpret_cast<ImTextureID>(Texture), {Size.x, Size.y});
	}

	auto BindMainViewportToWindow(const std::shared_ptr<MWindow>& Window) -> void
	{
		Window->SetTitleBarDarkMode(GetColorTheme() == EColorTheme::Dark);
		FMonaImGuiBackend::Get().BindMainViewportToWindow(Window);
	}

} // namespace Durin::MonaImGui
