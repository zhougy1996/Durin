#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialExpressionTypes.h"
#include "Materials/MaterialProperties.h"

namespace Durin
{
	enum class EMaterialShaderEntry : uint8;
	struct FMaterialCustomOutputSlot
	{
		FGuid Id;
		std::string_view Name;
		FMaterialValueSemantics Semantics;
		FMaterialProgramLiteral DefaultValue;
	};
	struct FMaterialCustomOutputDefinition
	{
		std::string_view FunctionName;
		std::string_view DisplayName;
		EMaterialShadingModel ShadingModel;
		EMaterialShaderEntry Entry;
		std::span<const FMaterialCustomOutputSlot> Outputs;
	};
	ENGINE_API auto GetMaterialCustomOutputs() -> const std::vector<FMaterialCustomOutputDefinition>&;
	ENGINE_API auto FindMaterialCustomOutputSlot(FGuid Id) -> const FMaterialCustomOutputSlot*;
}
