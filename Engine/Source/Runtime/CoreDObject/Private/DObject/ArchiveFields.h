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

	// Persisted field keys use display spelling and lexical numeric suffixes.
	// Borrow the pooled text for ordinary names instead of formatting every comparison.
	struct FArchiveFieldKey
	{
		const FName& DeclaringType;
		const FName& Name;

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

	auto ShouldSerializeReflectedProperty(const FArchive& Ar, const FProperty* Property) -> bool;
	auto FieldOwner(FProperty& Property, FName Fallback) -> FName;
}
