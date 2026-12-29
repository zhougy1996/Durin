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
			if (Entry.Name.empty() || std::ranges::count(Entries, Entry.Name, &FEntry::Name) != 1)
			{
				Error = "Invalid or duplicate attribute " + std::string(Entry.Name);
				return;
			}
			Entry.Order = 0;
			Entry.AffectsVisibility |= Entry.Reason == EMonaInvalidateWidgetReason::Visibility;
		}

		// Visit the entire visibility dependency closure before ordinary content.
		size_t Next = 1;
		constexpr size_t Visiting = std::numeric_limits<size_t>::max();
		auto Visit = [&](auto&& Self, FEntry& Entry, bool Visibility) -> bool {
			if (Entry.Order == Visiting)
			{
				Error = "Attribute dependency cycle at " + std::string(Entry.Name);
				return false;
			}
			if (Entry.Order) return true;
			Entry.Order = Visiting;
			Entry.AffectsVisibility = Visibility;
			if (!Entry.Prerequisite.empty())
			{
				auto It = std::ranges::find(Entries, Entry.Prerequisite, &FEntry::Name);
				if (It == Entries.end())
				{
					Error = "Unknown prerequisite " + std::string(Entry.Prerequisite) + " for " + std::string(Entry.Name);
					return false;
				}
				if (!Self(Self, *It, Visibility)) return false;
			}
			Entry.Order = Next++;
			return true;
		};
		for (auto& Entry : Entries)
			if (Entry.AffectsVisibility && !Visit(Visit, Entry, true)) return;
		for (auto& Entry : Entries)
			if (!Visit(Visit, Entry, false)) return;
	}

	auto FMonaAttributeDescriptor::Find(const MWidget& Owner, const void* Member) const -> const FMonaAttributeDefinition*
	{
		requiref(Error.empty(), "{}", Error);
		for (const auto& Entry : Entries)
			if (Entry.Address && Entry.Address(Owner) == Member) return &Entry;
		return nullptr;
	}
}
