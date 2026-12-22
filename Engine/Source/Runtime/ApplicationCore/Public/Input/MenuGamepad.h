#pragma once

#include "CoreMinimal.h"
#include "ApplicationCoreAPI.h"

namespace Durin
{
	struct FMenuGamepad
	{
		int Device = -1;
		bool Start = false;
		bool Back = false;
		bool Confirm = false;
		bool Up = false;
		bool Down = false;
	};

	enum class EMenuAction { None, Toggle, Back, Confirm, Previous, Next };

	struct FMenuNavigation
	{
		FMenuGamepad Previous;
		float Repeat = 0;
		APPLICATIONCORE_API auto Poll(FMenuGamepad Pad, float Delta) -> EMenuAction;
	};

	// Poll on the platform thread, after processing native events.
	APPLICATIONCORE_API auto PollMenuGamepad() -> FMenuGamepad;
}
