#include "MonaGlobals.h"

#include "Application/MonaApplication.h"
#include "Rendering/MonaRHIRenderer.h"
#include "MonaUIBackend.h"
#include "MonaCoreGlobals.h"
#include "RHI.h"
#include "ApplicationCore.h"

namespace Durin::Mona
{
	auto InitializeApplication() -> void
	{
		requiref(IsApplicationCoreInitialized(), "ApplicationCore must start before Mona.");
		FMonaApplication::Create();
		DURIN_DEBUG(STR("Platform services initialized"));
	}

	auto Shutdown() -> void
	{
		FMonaApplication::Shutdown();
	}

	auto InitializeRendering() -> void
	{
		requiref(FMonaApplication::IsInitialized() && GDynamicRHI, "Mona rendering requires the application and RHI.");
		FMonaApplication::Get().InitializeRenderer(std::make_unique<FMonaRHIRenderer>());
		DURIN_DEBUG(STR("Rendering services initialized"));
	}

	auto IsRenderingInitialized() -> bool
	{
		return FMonaApplication::IsInitialized()
			&& FMonaApplication::Get().GetRenderer() != nullptr;
	}

	auto NewFrame() -> void
	{
		if (IMonaUIBackend* Backend = GetActiveUIBackend())
		{
			Backend->NewFrame();
		}
	}

	auto Render() -> void
	{
		if (IMonaUIBackend* Backend = GetActiveUIBackend())
		{
			Backend->Render();
		}
	}

} // namespace Durin::Mona
