#pragma once

#include "DObject/Property.h"

namespace Durin
{
	class FMapProperty;
}

namespace Durin::Private
{
	// Borrow entries for one traversal. Offsets survive growth of the shared token buffer.
	struct FCanonicalMapEntries
	{
		struct FEntry
		{
			const void* Key;
			const void* Value;
			size_t Offset;
			size_t Size;
		};

		std::vector<FEntry> Entries;
		FByteBuffer Tokens;
		std::optional<FReflectedMapKeyError> Error;

		auto Collect(const FMapProperty& Map, const void* Container, uint32 ArrayIndex, uint64 Count) -> bool;
		auto Token(const FEntry& Entry) const -> FByteView
		{
			return FByteView(Tokens).subspan(Entry.Offset, Entry.Size);
		}
	};

	auto ComparePersistentProperty(const FProperty& Property, const void* Live, const void* Defaults,
		const FDefaultObjectGraphMap& Graph, FPropertyIdentityDiagnostic& Diagnostic) -> EPropertyIdentityResult;
}
