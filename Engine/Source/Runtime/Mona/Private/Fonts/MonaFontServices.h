#pragma once

#include "CoreMinimal.h"

#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaStyle;
}

namespace Durin::Mona
{
	// Application-thread font resources. Only the resulting coverage crosses threads.
	class FMonaFontServices
	{
	public:
		static auto Initialize() -> void;
		static auto Shutdown() -> void;
		static auto Shape(const std::string& Text, const FMonaStyle& Style, float Scale) -> std::shared_ptr<const FMonaTextLayout>;
	};
}
