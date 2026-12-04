#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class AActor;
}

namespace Durin::LevelEditor
{
	class DEdMode;

	struct FLevelViewportActions
	{
		std::function<bool(std::string_view)> ActivateEditMode;
		std::function<void(const DEdMode&, bool)> EndModeTransform;
		std::function<bool()> CancelTransform;
		std::function<void(AActor*)> FocusActor;
	};
}
