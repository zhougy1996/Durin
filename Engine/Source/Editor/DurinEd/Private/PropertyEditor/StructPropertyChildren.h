#pragma once

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/Property.h"
#include "Misc/StringHelper.h"
#include "PropertyEditor/PropertyRotation.h"
#include "PropertyEditor/PropertyView.h"

namespace Durin::PropertyEditor
{
	// Intrinsic vector axes use accessors and inherit visibility from the vector.
	// Quaternion coefficients are storage, not independently editable rotation angles.
	inline auto IsVectorStruct(const DStruct* Type) -> bool
	{
		if (!Type) return false;
		return Type == Z_Construct_DStruct_FVector2() || Type == Z_Construct_DStruct_FVector3()
			|| Type == Z_Construct_DStruct_FVector4() || Type == Z_Construct_DStruct_FVector2f()
			|| Type == Z_Construct_DStruct_FVector3f() || Type == Z_Construct_DStruct_FVector4f();
	}

	inline auto IsVectorAxis(const FProperty& Field) -> bool
	{
		return Field.HasValueAccessors() && IsVectorStruct(Cast<DStruct>(Field.GetOwnerVariant().ToDObject()));
	}

	inline auto GetChildStruct(const FProperty& Property) -> DStruct*
	{
		if (Property.GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return nullptr;
		auto* Type = static_cast<const FStructProperty&>(Property).GetStruct();
		if (Type == Z_Construct_DStruct_FQuat()) return FPropertyRotation::StaticStruct();
		return Type && Type->HasCompleteAuthoredFields() ? Type : nullptr;
	}

	inline auto IsVisibleField(const FProperty& Child) -> bool
	{
		if (Child.HasAnyPropertyFlags(EPropertyFlags::Edit)) return true;
		const auto* Type = Cast<DStruct>(Child.GetOwnerVariant().ToDObject());
		return IsVectorStruct(Type) || Type == Z_Construct_DStruct_FTransform() || Type == Z_Construct_DStruct_FLinearColor();
	}

	// Share descriptor traversal between search admission and retained row construction.
	template<typename TVisit>
	auto VisitStructChildren(const FProperty& Parent, std::string_view Filter, TVisit Visit) -> bool
	{
		auto* Type = GetChildStruct(Parent);
		if (!Type) return false;
		bool Stop = false;
		Type->ForEachProperty([&](FProperty* Child) {
			if (Stop || !Child || Child->GetArrayDim() != 1 || !IsVisibleField(*Child)) return;
			if (Type == Z_Construct_DStruct_FLinearColor() && Child->NamePrivate == "A"
				&& Parent.GetMetaData("HideAlpha") == "true") return;
			const auto& Meta = Child->GetTypedMetadata();
			const bool Match = Filter.empty() || StringUtils::ContainsInsensitive(Child->NamePrivate.ToString(), Filter)
				|| StringUtils::ContainsInsensitive(MakePropertyLabel(*Child), Filter)
				|| StringUtils::ContainsInsensitive(Meta.Category, Filter) || StringUtils::ContainsInsensitive(Meta.ToolTip, Filter);
			Stop = Visit(*Child, Match ? std::string_view{} : Filter);
		});
		return Stop;
	}

	inline auto MatchesChildSearch(const FProperty& Parent, std::string_view Filter, size_t Depth = 0) -> bool
	{
		if (Filter.empty()) return true;
		if (Depth >= PropertyIdentityMaxDepth) return false;
		if (Parent.GetKind() == DurinCodeGen::EPropertyGenFlags::Array)
		{
			const auto* Inner = static_cast<const FArrayProperty&>(Parent).GetInner();
			return Inner && MatchesChildSearch(*Inner, Filter, Depth + 1);
		}
		return VisitStructChildren(Parent, Filter, [&](const FProperty& Child, std::string_view Remaining) {
			return MatchesChildSearch(Child, Remaining, Depth + 1);
		});
	}
}
