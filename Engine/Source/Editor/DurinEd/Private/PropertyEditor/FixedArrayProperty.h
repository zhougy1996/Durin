#pragma once

#include "CoreMinimal.h"
#include "DObject/Class.h"
#include "DObject/Property.h"

namespace Durin::PropertyEditor
{
	auto MakeMemberLabel(const FProperty& Property) -> std::string;

	// ArrayIndexEnum maps numeric enum values to storage indices; unknown metadata
	// falls back to ordinary array editing so a typo cannot hide authored data.
	inline auto GetArrayIndexEnum(const FProperty& Property) -> DEnum*
	{
		if (Property.GetArrayDim() <= 1) return nullptr;
		const std::string_view EnumName = Property.GetMetaData(FName("ArrayIndexEnum"));
		return EnumName.empty() ? nullptr : FindEnumByQualifiedName(FName(EnumName));
	}

	inline auto IsVisibleArrayIndex(const FProperty& Property, uint32 ArrayIndex) -> bool
	{
		const DEnum* Enum = GetArrayIndexEnum(Property);
		return !Enum || Enum->FindValueRecordByValue(ArrayIndex) != nullptr;
	}

	inline auto ForEachLayoutIndex(const FProperty& Property, std::optional<uint32> Selected, const auto& Visit) -> void
	{
		if (Selected)
		{
			if (*Selected < Property.GetArrayDim() && IsVisibleArrayIndex(Property, *Selected)) Visit(*Selected);
			return;
		}
		const auto* Enum = GetArrayIndexEnum(Property);
		for (uint32 Index = 0; Index < Property.GetArrayDim(); ++Index)
			if (!Enum || Enum->FindValueRecordByValue(Index)) Visit(Index);
	}
}
