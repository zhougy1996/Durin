#pragma once

#include "DObject/Archive.h"

namespace Durin
{
	class FMapProperty;
}

namespace Durin::Private
{
	struct FCanonicalMapEntries;
	struct FCanonicalMapKeys;

	auto BuildUniqueMapKeys(FArchive& Ar, FCanonicalMapEntries& Map) -> const FCanonicalMapKeys*;

	// Reflected package containers can consume the payload after its count.
	// Entry addresses and array bytes are borrowed for the duration of each call.
	struct IContainerCapture
	{
		virtual auto WriteNumericArray(FByteView Bytes) -> void = 0;
		// Return ordered keys only if individual key and value scopes are needed.
		virtual auto PrepareMap(const FMapProperty& Property, FCanonicalMapEntries& Map) -> const FCanonicalMapKeys* = 0;
	protected:
		~IContainerCapture() = default;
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
