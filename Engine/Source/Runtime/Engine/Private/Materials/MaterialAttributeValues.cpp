#include "Materials/MaterialAttributeValues.h"
#include "Materials/MaterialAttributeDefinitionMap.h"

namespace Durin
{
	auto FMaterialAttributeValues::Get(EMaterialProperty Property) -> FMaterialAttributeValue&
	{
		const auto* Definition = FMaterialAttributeDefinitionMap::Find(Property);
		check(Definition);
		for (auto& Value : Bindings) if (Value.AttributeID == Definition->AttributeID) return Value;
		Bindings.reserve(64);
		Bindings.push_back({Definition->AttributeID, {}, Definition->DefaultValue});
		return Bindings.back();
	}
	auto FMaterialAttributeValues::Get(EMaterialProperty Property) const -> const FMaterialAttributeValue&
	{
		const auto ID = FMaterialAttributeDefinitionMap::GetID(Property);
		for (const auto& Value : Bindings) if (Value.AttributeID == ID) return Value;
		static const auto Defaults = [] {
			FMaterialAttributeValues Result;
			for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions()) Result.Get(Definition.Property);
			return Result;
		}();
		for (const auto& Value : Defaults.Bindings) if (Value.AttributeID == ID) return Value;
		check(false);
		return Defaults.Bindings.front();
	}
}
