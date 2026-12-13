#pragma once
#include "CoreMinimal.h"
#include "EngineAPI.h"
namespace Durin { class DMaterial; struct FMaterialShaderMapId; }
namespace Durin::MaterialBuildPrivate
{
	ENGINE_API auto ClearCachedExpressionSourcesForTests(const DMaterial& Material, FMaterialShaderMapId Id) -> bool;
	// Captured on the submitting thread by new asynchronous material producers only.
	ENGINE_API auto SetMaterialCompileStartHookForTests(std::function<void()> Hook) -> void;
	// Invoked after detaching a completion, outside the compilation-state lock.
	ENGINE_API auto SetResultFanoutHookForTests(std::function<void()> Hook) -> void;
}
