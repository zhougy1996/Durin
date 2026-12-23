#pragma once

#include "CoreMinimal.h"

#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaTextStyle;
}

namespace Durin::Mona
{
	struct FCaretStop
	{
		size_t Byte;
		float X;
	};
	// Application-thread font resources. Only the resulting coverage crosses threads.
	class FMonaFontServices
	{
	public:
		static auto Initialize() -> void;
		static auto Shutdown() -> void;
		static auto Shape(const std::string& Text, const FMonaTextStyle& Style, float Scale,
			std::vector<FCaretStop>* Stops = nullptr) -> std::shared_ptr<const FMonaTextLayout>;
	};
}
