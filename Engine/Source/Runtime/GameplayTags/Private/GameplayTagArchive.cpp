#include "GameplayTagArchive.h"

#include "GameplayTagContainer.h"

namespace Durin::GameplayTags
{
	auto BeginValue(FArchive& Ar) -> bool
	{
		if (Ar.IsError() || !Ar.IsCurrentFieldAvailable()) return false;
		uint8 Version = 1;
		Ar << Version;
		if (Version != 1) Ar.SetError("Unsupported gameplay tag format version.");
		return !Ar.IsError();
	}

	auto TransferName(FArchive& Ar, const FGameplayTagDictionary& Context, FGameplayTag& Tag) -> void
	{
		std::string Text;
		if (Ar.IsSaving()) Text = Tag.GetText();
		SerializeBoundedString(Ar, Text, MaxNameBytes);
		if (Ar.IsError()) return;
		auto Resolved = Context.Find(Text);
		if (!Resolved.IsValid() || Resolved.GetText() != Text)
		{
			Ar.SetError("Unknown or noncanonical gameplay tag: " + Text);
			return;
		}
		if (Ar.IsLoading()) Tag = std::move(Resolved);
	}
}

namespace Durin
{
	auto FGameplayTag::Serialize(FArchive& Ar, const FGameplayTagDictionary& Context) -> void
	{
		if (!GameplayTags::BeginValue(Ar)) return;
		bool Present = IsValid();
		Ar << Present;
		if (Ar.IsError()) return;
		if (Present) GameplayTags::TransferName(Ar, Context, *this);
		else if (Ar.IsLoading()) *this = {};
	}

	auto FGameplayTagContainer::Serialize(FArchive& Ar, const FGameplayTagDictionary& Context) -> void
	{
		if (!GameplayTags::BeginValue(Ar)) return;
		uint32 Count = Ar.IsSaving() ? static_cast<uint32>(Explicit.size()) : 0;
		Ar << Count;
		if (Ar.IsError()) return;
		if (Count > Context.Num())
		{
			Ar.SetError("Gameplay tag count exceeds dictionary size.");
			return;
		}
		if (Ar.IsSaving())
		{
			std::vector<FGameplayTag> Sorted(Explicit.begin(), Explicit.end());
			std::ranges::sort(Sorted, {}, &FGameplayTag::GetText);
			for (auto& Tag : Sorted)
			{
				GameplayTags::TransferName(Ar, Context, Tag);
				if (Ar.IsError()) return;
			}
			return;
		}

		FGameplayTagContainer Loaded(Context);
		std::string_view Previous;
		for (uint32 I = 0; I < Count; ++I)
		{
			FGameplayTag Tag;
			GameplayTags::TransferName(Ar, Context, Tag);
			if (Ar.IsError()) return;
			if (Tag.GetText() <= Previous)
			{
				Ar.SetError("Duplicate or unordered gameplay tag.");
				return;
			}
			Previous = Tag.GetText();
			Loaded.Explicit.insert(Tag);
		}
		Loaded.RebuildParents();
		*this = std::move(Loaded);
	}
}
