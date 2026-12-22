#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	struct FMonaStyle;
	struct FMonaTextMask;
}

namespace Durin::Mona
{
	// Application-thread font resources. Only the resulting coverage crosses threads.
	class FMonaFontServices
	{
	public:
		static auto Initialize() -> void;
		static auto Shutdown() -> void;
		static auto Shape(const std::string& Text, const FMonaStyle& Style) -> std::shared_ptr<const FMonaTextMask>;
	};
}
