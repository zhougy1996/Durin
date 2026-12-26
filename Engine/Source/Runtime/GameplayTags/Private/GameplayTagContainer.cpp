#include "GameplayTagContainer.h"

namespace Durin
{
	auto FGameplayTagContainer::AddParents(const FGameplayTag& Tag) -> void
	{
		for (auto Parent = Tag.GetParent(); Parent.IsValid(); Parent = Parent.GetParent())
			if (!Parents.insert(Parent.GetName()).second) break;
	}

	auto FGameplayTagContainer::RebuildParents() -> void
	{
		Parents.clear();
		for (const auto& Tag : Explicit) AddParents(Tag);
	}

	auto FGameplayTagContainer::AddTag(const FGameplayTag& Tag) -> bool
	{
		auto Local = Dictionary.Find(Tag.GetText());
		if (!Local.IsValid() || !Explicit.insert(Local).second) return false;
		AddParents(Local);
		return true;
	}

	auto FGameplayTagContainer::AddLeafTag(const FGameplayTag& Tag) -> bool
	{
		if (Explicit.contains(Tag)) return true;
		if (Parents.contains(Tag.GetName()) || !AddTag(Tag)) return false;
		// Each erased ancestor is still covered by the newly inserted leaf.
		for (auto Parent = Tag.GetParent(); Parent.IsValid(); Parent = Parent.GetParent())
			Explicit.erase(Parent);
		return true;
	}

	auto FGameplayTagContainer::RemoveTag(const FGameplayTag& Tag) -> bool
	{
		if (!Explicit.erase(Tag)) return false;
		RebuildParents();
		return true;
	}

	auto FGameplayTagContainer::Reset() -> void
	{
		Explicit.clear();
		Parents.clear();
	}

	auto FGameplayTagContainer::HasTag(const FGameplayTag& Tag, EGameplayTagMatch Match) const -> bool
	{
		return Explicit.contains(Tag) || (Match == EGameplayTagMatch::Hierarchical && Parents.contains(Tag.GetName()));
	}

	auto FGameplayTagContainer::HasAny(const FGameplayTagContainer& Tags, EGameplayTagMatch Match) const -> bool
	{
		return std::ranges::any_of(Tags.Explicit, [&](const auto& Tag) { return HasTag(Tag, Match); });
	}

	auto FGameplayTagContainer::HasAll(const FGameplayTagContainer& Tags, EGameplayTagMatch Match) const -> bool
	{
		return std::ranges::all_of(Tags.Explicit, [&](const auto& Tag) { return HasTag(Tag, Match); });
	}
}
