#include "MonaGlobals.h"

#include "Application/MonaApplication.h"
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

	auto IsRenderingInitialized() -> bool
	{
		return FMonaApplication::IsInitialized()
			&& FMonaApplication::Get().GetRenderer() != nullptr;
	}
} // namespace Durin::Mona
