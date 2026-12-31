#include "Widgets/MonaAttribute.h"

namespace Durin
{
	FMonaAttributeDescriptor::FMonaAttributeDescriptor(std::initializer_list<FMember> Members)
		: Entries(Members) {}

	FMonaAttributeDescriptor::FMonaAttributeDescriptor(const FMonaAttributeDescriptor& Parent,
		std::initializer_list<FMember> Members) : Entries(Parent.Entries)
	{
		Entries.insert(Entries.end(), Members.begin(), Members.end());
	}

	auto FMonaAttributeDescriptor::GetDefinition(const MWidget& Owner, const void* Member) const -> FMonaAttributeDefinition
	{
		for (size_t I = 0; I < Entries.size(); ++I)
			if (Entries[I].Address(Owner) == Member)
				return {.OnChanged = Entries[I].OnChanged, .Order = I + 1};
		return {};
	}
}
