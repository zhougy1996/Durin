#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Selects which layer owns a window's visible frame and title bar.
	enum class EWindowDecorationMode : uint8
	{
		System,
		CustomTitleBar,
		None
	};

	// Describes the initial placement and presentation of a platform window.
	struct FGenericWindowDefinition
	{
		// Position is always in platform screen coordinates.
		float XDesiredPositionOnScreen;
		float YDesiredPositionOnScreen;

		float WidthDesiredOnScreen;
		float HeightDesiredOnScreen;

		// Windows can scale the requested logical client size as the monitor DPI changes.
		bool bScaleToMonitor = false;
		EWindowDecorationMode DecorationMode = EWindowDecorationMode::System;

		std::string Title;
	};
}
