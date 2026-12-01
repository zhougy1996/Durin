#pragma once

#include "CoreMinimal.h"
#include "LevelEditorAPI.h"
#include "Viewport/TransformGizmoTypes.h"

namespace Durin::LevelEditor
{
	class FLevelEditorSelectionSet;
	LEVELEDITOR_API auto MakeActorTransformGizmoTargets(const FLevelEditorSelectionSet& Selection) -> FTransformGizmoTargetSet;
} // namespace Durin::LevelEditor
