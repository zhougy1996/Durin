#pragma once

#include "DObject/Property.h"

namespace Durin
{
	class FMapProperty;
}

namespace Durin::Private
{
	// Indices refer to visitation order. Only this pointer-free part survives harvest.
	struct FCanonicalMapKeys
	{
		struct FKey
		{
			size_t Offset;
			size_t Size;
			size_t Index;
		};
		std::vector<FKey> Order;
		FByteBuffer Tokens;

		auto Token(const FKey& Key) const -> FByteView
		{
			return FByteView(Tokens).subspan(Key.Offset, Key.Size);
		}
	};

	struct FCanonicalMapEntries
	{
		struct FEntry { const void* Key; const void* Value; };
		std::vector<FEntry> Entries;
		const FProperty* KeyProperty = nullptr;
		FCanonicalMapKeys Keys;
		std::optional<FReflectedMapKeyError> Error;

		auto Collect(const FMapProperty& Map, const void* Container, uint32 ArrayIndex, uint64 Count) -> bool;
		auto BuildKeys() -> const FCanonicalMapKeys*;
		auto MatchKeys(const FCanonicalMapKeys& Expected) -> const FCanonicalMapKeys*;
	};

	auto ComparePersistentProperty(const FProperty& Property, const void* Live, const void* Defaults,
		const FDefaultObjectGraphMap& Graph, FPropertyIdentityDiagnostic& Diagnostic) -> EPropertyIdentityResult;
}
