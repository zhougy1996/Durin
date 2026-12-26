#pragma once

#include "CoreMinimal.h"

#include "Fonts/MonaTextMetrics.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaTextStyle;
}

namespace Durin::Mona
{
	namespace Review
	{
		struct FTextProbe;
		extern thread_local FTextProbe* TextProbe;
	}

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
