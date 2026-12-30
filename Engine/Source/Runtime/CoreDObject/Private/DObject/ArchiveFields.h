#pragma once

#include "DObject/Archive.h"

namespace Durin
{
	enum class EPropertyScope : uint8;
}

namespace Durin::Private
{
	// Borrows the active slot and storage for the duration of SerializeItem.
	struct FPropertyItem
	{
		FObjectArchive& Ar;
		FStructuredArchive::FSlot&& Slot;
		void* Container;
		uint32 ArrayIndex;
		bool bIncludeRawObjectReferences;
	};

	auto IncludeProperty(FObjectArchive& Ar, FProperty& Property, bool bIncludeRawObjectReferences) -> bool;
	auto SerializeReflectedFields(FObjectArchive& Ar, FStructuredArchive::FRecord& Record, const DStructBase& Type,
		FName Owner, void* Container, EPropertyScope Scope, bool bIncludeRawObjectReferences,
		std::vector<FName>* OmittedProperties = nullptr) -> void;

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
