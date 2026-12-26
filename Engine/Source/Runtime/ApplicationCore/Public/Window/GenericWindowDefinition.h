#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FGenericWindow;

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
		// An owned popup stays above its owner without activating or entering the taskbar.
		// Keep the platform owner alive until the child has released its native handle.
		std::shared_ptr<FGenericWindow> PopupOwner;
		bool bMousePassthrough = false;
		EWindowDecorationMode DecorationMode = EWindowDecorationMode::System;

		std::string Title;
		FVector2f MinimumClientSize{}; // Logical units. Zero leaves the platform default.
	};
}
