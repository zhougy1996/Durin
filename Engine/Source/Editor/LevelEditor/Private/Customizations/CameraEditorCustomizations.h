#pragma once

#include "CoreMinimal.h"

#include "LevelEditorCustomizations.h"

namespace Durin::LevelEditor
{
	auto CreateCameraComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer>;
}
