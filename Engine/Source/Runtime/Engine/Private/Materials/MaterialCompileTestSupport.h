#pragma once
#include "CoreMinimal.h"
#include "EngineAPI.h"
namespace Durin { class DMaterial; struct FMaterialShaderMapId; }
namespace Durin::MaterialBuildPrivate
{
	enum class ETranslationStep { UpdateCachedExpressionData, ResidentHit, WalkGraph, CaptureInput, Normalize, Translate, ValidateIR, ValidateDomain, Reuse, ResolveShaders, EncodeCanonicalIR, HashMaterialIdentity };
	ENGINE_API auto SetTranslationStepHookForTests(std::function<void(ETranslationStep)> Hook) -> void;
	ENGINE_API auto ClearCachedExpressionSourcesForTests(const DMaterial& Material, FMaterialShaderMapId Id) -> bool;
	ENGINE_API auto SetEntryDependencyHashHookForTests(std::function<void(std::string_view)> Hook) -> void;
	auto TraceTranslationStep(ETranslationStep Step) -> void;
	// Invoked after detaching a completion, outside the compilation-state lock.
	ENGINE_API auto SetResultFanoutHookForTests(std::function<void()> Hook) -> void;
	ENGINE_API auto SetMaterialJobSubmitHookForTests(std::function<void(std::string_view)> Hook) -> void;
	// Empty entry denotes the aggregate source retained for the material editor.
	ENGINE_API auto SetMaterialSlangGenerationHookForTests(std::function<void(std::string_view)> Hook) -> void;
}
