#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class AActor;
	enum class EPlayStartLocation : uint8;
	enum class EPlayDestination : uint8;
}

namespace Durin::LevelEditor
{
	class DEdMode;

	struct FViewportPlayControls
	{
		std::function<void(EPlayStartLocation, EPlayDestination)> StartPlay;
		std::function<void(bool)> ApplyPlayChanges;
		bool bSimulatePhysics = true;
	};

	struct FLevelViewportActions
	{
		std::function<bool(std::string_view)> ActivateEditMode;
		std::function<void(const DEdMode&, bool)> EndModeTransform;
		std::function<bool()> CancelTransform;
		std::function<void(AActor*)> FocusActor;
	};
}
