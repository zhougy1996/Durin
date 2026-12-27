#pragma once

#include "DObject/Archive.h"

namespace Durin::Private
{
	// Opt in only when the archive can consume a whole numeric payload after the count
	// without observing element paths. The borrowed bytes are valid for this call only.
	struct INumericArrayWriter
	{
		virtual auto WriteNumericArray(FByteView Bytes) -> void = 0;
	protected:
		~INumericArrayWriter() = default;
	};

	// Persisted field keys use display spelling and lexical numeric suffixes.
	// Borrow the pooled text for ordinary names instead of formatting every comparison.
	struct FArchiveFieldKey
	{
		const FName& DeclaringType;
		const FName& Name;

		static auto From(const FArchiveFieldDescriptor& Field) -> FArchiveFieldKey
		{
			return {Field.DeclaringType, Field.Name};
		}

		auto operator==(const FArchiveFieldKey& Other) const -> bool
		{
			return DeclaringType.Equals(Other.DeclaringType, ENameCase::CaseSensitive)
				&& Name.Equals(Other.Name, ENameCase::CaseSensitive);
		}

		auto operator<=>(const FArchiveFieldKey& Other) const -> std::strong_ordering
		{
			auto Compare = [](const FName& A, const FName& B) {
				if (A.Equals(B, ENameCase::CaseSensitive)) return std::strong_ordering::equal;
				if (!A.HasNumber() && !B.HasNumber()) return A.GetPlainNameView() <=> B.GetPlainNameView();
				return A.ToString() <=> B.ToString();
			};
			if (auto Order = Compare(DeclaringType, Other.DeclaringType); Order != 0) return Order;
			return Compare(Name, Other.Name);
		}
	};

	inline auto DescriptorEquivalent(const FArchiveFieldDescriptor& Left, const FArchiveFieldDescriptor& Right) -> bool
	{
		return FArchiveFieldKey::From(Left) == FArchiveFieldKey::From(Right)
			&& Left.ArrayDimension == Right.ArrayDimension
			&& Left.PropertyFlags == Right.PropertyFlags
			&& AreArchiveLogicalTypesEquivalent(Left.LogicalType, Right.LogicalType);
	}
}
