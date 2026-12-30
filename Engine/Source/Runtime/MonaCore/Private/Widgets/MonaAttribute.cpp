#include "Widgets/MonaAttribute.h"

#include "Misc/AssertionMacros.h"

namespace Durin
{
	FMonaAttributeDescriptor::FMonaAttributeDescriptor(std::initializer_list<FMonaAttributeDefinition> Definitions)
		: Entries(Definitions)
	{
		Resolve();
	}

	FMonaAttributeDescriptor::FMonaAttributeDescriptor(const FMonaAttributeDescriptor& Parent,
		std::initializer_list<FMonaAttributeDefinition> Definitions) : Entries(Parent.Entries)
	{
		Entries.insert(Entries.end(), Definitions.begin(), Definitions.end());
		Resolve();
	}

	auto FMonaAttributeDescriptor::Resolve() -> void
	{
		using FEntry = FMonaAttributeDefinition;
		for (auto& Entry : Entries)
		{
			requiref(!Entry.Name.empty() && std::ranges::count(Entries, Entry.Name, &FEntry::Name) == 1,
				"Invalid or duplicate attribute {}", Entry.Name);
			Entry.Order = 0;
		}

		// Visit the entire visibility dependency closure before ordinary content.
		size_t Next = 1;
		constexpr size_t Visiting = std::numeric_limits<size_t>::max();
		auto Visit = [&](auto&& Self, FEntry& Entry, bool Visibility) -> void {
			requiref(Entry.Order != Visiting, "Attribute dependency cycle at {}", Entry.Name);
			if (Entry.Order) return;
			Entry.Order = Visiting;
			Entry.AffectsVisibility = Visibility;
			if (!Entry.Prerequisite.empty())
			{
				auto It = std::ranges::find(Entries, Entry.Prerequisite, &FEntry::Name);
				requiref(It != Entries.end(), "Unknown prerequisite {} for {}", Entry.Prerequisite, Entry.Name);
				Self(Self, *It, Visibility);
			}
			Entry.Order = Next++;
		};
		for (auto& Entry : Entries)
			if (Entry.AffectsVisibility) Visit(Visit, Entry, true);
		for (auto& Entry : Entries)
			Visit(Visit, Entry, false);
	}

	auto FMonaAttributeDescriptor::Find(const MWidget& Owner, const void* Member) const -> const FMonaAttributeDefinition*
	{
		for (const auto& Entry : Entries)
			if (Entry.Address && Entry.Address(Owner) == Member) return &Entry;
		return nullptr;
	}
}
