#pragma once

#include "DObject/DefaultDeltaPlan.h"

namespace Durin::Private
{
	// Persisted field keys use display spelling and lexical numeric suffixes.
	// Borrow the pooled text for ordinary names instead of formatting every comparison.
	struct FDeltaFieldKey
	{
		const FName& DeclaringType;
		const FName& Name;

		static auto From(const FArchiveFieldDescriptor& Field) -> FDeltaFieldKey
		{
			return {Field.DeclaringType, Field.Name};
		}

		auto operator==(const FDeltaFieldKey& Other) const -> bool
		{
			return DeclaringType.Equals(Other.DeclaringType, ENameCase::CaseSensitive)
				&& Name.Equals(Other.Name, ENameCase::CaseSensitive);
		}

		auto operator<=>(const FDeltaFieldKey& Other) const -> std::strong_ordering
		{
			auto Compare = [](const FName& A, const FName& B) {
				if (A.Equals(B, ENameCase::CaseSensitive)) return std::strong_ordering::equal;
				if (!A.HasNumber() && !B.HasNumber()) return A.GetPlainNameView() <=> B.GetPlainNameView();
				return A.ToString() <=> B.ToString();
			};
			if (auto Order = Compare(DeclaringType, Other.DeclaringType); Order != 0) return Order;
			return Compare(Name, Other.Name);
		}

		static auto Of(const FDefaultDeltaFieldPlan& Field) -> FDeltaFieldKey
		{
			return {Field.DeclaringType, Field.Name};
		}

		auto Find(std::span<const FDefaultDeltaFieldPlan> Fields, size_t Hint = 0) const -> const FDefaultDeltaFieldPlan*
		{
			if (Hint < Fields.size() && Of(Fields[Hint]) == *this) return &Fields[Hint];
			const auto It = std::ranges::lower_bound(Fields, *this, {}, Of);
			return It != Fields.end() && Of(*It) == *this ? &*It : nullptr;
		}
	};

	inline auto DescriptorEquivalent(const FArchiveFieldDescriptor& Left, const FArchiveFieldDescriptor& Right) -> bool
	{
		return FDeltaFieldKey::From(Left) == FDeltaFieldKey::From(Right)
			&& Left.ArrayDimension == Right.ArrayDimension
			&& Left.PropertyFlags == Right.PropertyFlags
			&& AreArchiveLogicalTypesEquivalent(Left.LogicalType, Right.LogicalType);
	}
}
