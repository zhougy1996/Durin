#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	enum class EEndPlayReason : uint8
	{
		Destroyed,
		LevelTransition,
		EndPlayInEditor,
		RemovedFromWorld,
		Quit
	};
}
