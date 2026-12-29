#include "MonaGlobals.h"

#include "Framework/Application/SlateApplication.h"
#include "ApplicationCore.h"

namespace Durin::Mona
{
	auto InitializeApplication() -> void
	{
		requiref(IsApplicationCoreInitialized(), "ApplicationCore must start before Mona.");
		FSlateApplication::Create();
		DURIN_DEBUG(STR("Platform services initialized"));
	}

	auto Shutdown() -> void
	{
		FSlateApplication::Shutdown();
	}
} // namespace Durin::Mona
