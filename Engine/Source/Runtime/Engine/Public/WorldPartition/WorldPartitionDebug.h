#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"
#include "EngineAPI.h"
#include "Math/Box.h"

#if DURIN_WITH_EDITOR
namespace Durin
{
	class AActor;
	class DWorld;
	struct FSceneViewParameters;

	// Detached editor snapshot. No actor references or generated packages survive the query.
	struct FWorldPartitionPreview
	{
		std::vector<FBox> ActorBounds;
		std::vector<FBox> CellBounds;
		std::string Label;

		ENGINE_API static auto Build(const DWorld& World, std::span<const TObjectPtr<AActor>> Selection)
			-> FWorldPartitionPreview;
		ENGINE_API void Draw(FSceneViewParameters& View) const;
	};
}
#endif
