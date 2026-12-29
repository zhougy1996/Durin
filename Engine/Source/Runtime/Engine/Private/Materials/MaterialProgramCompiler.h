#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "RHIDefinitions.h"
#include "ShaderCore.h"

#include "EngineAPI.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialIR.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialCustomOutput.h"
#include "Shader/MaterialShaderIdentity.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	class DMaterialInterface;

	struct FMaterialCompilerEnvironment
	{
		FGuid BaseMaterialId;
		FXxHash128 ExpressionDependencies{};
		std::string CompilerIdentity;
		FShaderTargetIdentity Target;
		bool bIncludeEditorPasses = true;
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		std::vector<FMaterialStaticBoolValue> StaticBools;
		std::vector<FMaterialCompilerDependency> Dependencies;
		FMaterialResourceLimits ResourceLimits;

		auto GetShaderSelection() const -> FMaterialShaderSelectionContext
		{
			return {Target, Quality, FeatureLevel, bIncludeEditorPasses};
		}
	};

	namespace MIR
	{
		// Graph data is immutable once published and can outlive a shader source revision.
		struct FGraphSnapshot
		{
			FModule IR;
			std::vector<FMaterialCompilerParameterDeclaration> Parameters;
			std::vector<FMaterialParameterCollectionLayout> Collections;
			FMaterialStaticProperties StaticProperties;
		};
	}
}
#endif
