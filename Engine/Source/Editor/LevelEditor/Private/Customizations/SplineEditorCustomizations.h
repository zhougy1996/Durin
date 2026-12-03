#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailCustomization.h"

#include "LevelEditorCustomizations.h"

namespace Durin::LevelEditor
{
	auto CreateSplineComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer>;
	auto CreateSplineDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;
	auto CreateSplineMeshActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;
} // namespace Durin::LevelEditor
