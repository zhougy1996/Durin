#pragma once

#include "CoreMinimal.h"
#include "MonaCoreAPI.h"

namespace Durin::Mona
{
	// Headless and desktop applications share a font context on their UI thread.
	// Mona supplies the backend lazily. Published draws never retain this context.
	struct FMonaFontContext
	{
		MONACORE_API static auto Current() -> std::shared_ptr<FMonaFontContext>;

		struct FBackend;
		std::shared_ptr<FBackend> Backend;
	};
}
