#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"
#include "Materials/MaterialExpressionTypes.h"
#include "Materials/MaterialDomain.h"

#include "MaterialAttributeValues.gen.h"

namespace Durin
{
	DSTRUCT()
	struct FMaterialProgramLink
	{
		GENERATED_BODY()

		DPROPERTY()
		FGuid SourceNodeId;

		DPROPERTY()
		uint8 SourceOutputIndex = 0;

		DPROPERTY()
		FGuid SourceOutputId;

		auto operator==(const FMaterialProgramLink&) const -> bool = default;
	};

	DSTRUCT()
	struct FMaterialAttributeValue
	{
		GENERATED_BODY()
		DPROPERTY()
		FGuid AttributeID;
		DPROPERTY()
		FMaterialProgramLink Connection;
		DPROPERTY()
		FMaterialProgramLiteral Literal;
		auto operator==(const FMaterialAttributeValue&) const -> bool = default;
	};
	DSTRUCT()
	struct FMaterialAttributeValues
	{
		GENERATED_BODY()
		DPROPERTY()
		FMaterialProgramLink Attributes;
		DPROPERTY()
		std::vector<FMaterialAttributeValue> Bindings;
		ENGINE_API auto Get(EMaterialProperty Property) -> FMaterialAttributeValue&;
		ENGINE_API auto Get(EMaterialProperty Property) const -> const FMaterialAttributeValue&;
		auto operator==(const FMaterialAttributeValues&) const -> bool = default;
	};
}
