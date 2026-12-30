#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialExpressionTypes.h"
#include "Materials/MaterialProperties.h"

namespace Durin
{
	ENGINE_API auto GetMaterialSurfaceOutputSemantics(EMaterialProperty Output)
		-> FMaterialValueSemantics;
	ENGINE_API auto GetMaterialSurfaceOutputType(EMaterialProperty Output)
		-> EMaterialProgramValueType;

	struct FMaterialAttributeDefinition
	{
		FGuid AttributeID;
		EMaterialProperty Property;
		std::string_view Name;
		FMaterialValueSemantics Semantics;
		FMaterialProgramLiteral DefaultValue;
	};
	class FMaterialAttributeDefinitionMap
	{
	public:
		ENGINE_API static auto GetDefinitions() -> std::span<const FMaterialAttributeDefinition>;
		ENGINE_API static auto Find(FGuid AttributeID) -> const FMaterialAttributeDefinition*;
		ENGINE_API static auto Find(EMaterialProperty Property) -> const FMaterialAttributeDefinition*;
		ENGINE_API static auto GetID(EMaterialProperty Property) -> FGuid;
		ENGINE_API static auto GetActiveProperties(EMaterialDomain Domain,
			const FMaterialStaticProperties& Properties) -> std::vector<EMaterialProperty>;
	};
}
