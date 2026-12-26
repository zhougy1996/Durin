#pragma once

#include "CoreMinimal.h"
#include "GameplayTag.h"

namespace Durin
{
	enum class EGameplayTagMatch : uint8 { Hierarchical = 0, Exact = 1 };

	// Only explicit tags participate in iteration, equality and hashing.
	class FGameplayTagContainer
	{
	public:
		explicit FGameplayTagContainer(FGameplayTagDictionary InDictionary) : Dictionary(std::move(InDictionary)) {}

		GAMEPLAYTAGS_API auto AddTag(const FGameplayTag& Tag) -> bool;
		GAMEPLAYTAGS_API auto AddLeafTag(const FGameplayTag& Tag) -> bool;
		GAMEPLAYTAGS_API auto RemoveTag(const FGameplayTag& Tag) -> bool;
		GAMEPLAYTAGS_API auto Reset() -> void;
		GAMEPLAYTAGS_API auto HasTag(const FGameplayTag& Tag, EGameplayTagMatch Match = EGameplayTagMatch::Hierarchical) const -> bool;
		GAMEPLAYTAGS_API auto HasAny(const FGameplayTagContainer& Tags, EGameplayTagMatch Match = EGameplayTagMatch::Hierarchical) const -> bool;
		GAMEPLAYTAGS_API auto HasAll(const FGameplayTagContainer& Tags, EGameplayTagMatch Match = EGameplayTagMatch::Hierarchical) const -> bool;
		GAMEPLAYTAGS_API auto Serialize(FArchive& Ar, const FGameplayTagDictionary& Context) -> void;
		auto GetExplicitTags() const -> const auto& { return Explicit; }
		auto GetDictionary() const -> const FGameplayTagDictionary& { return Dictionary; }
		auto operator==(const FGameplayTagContainer& Other) const -> bool { return Explicit == Other.Explicit; }

		friend auto GetTypeHash(const FGameplayTagContainer& Container) -> uint64
		{
			uint64 Hash = 0;
			for (const auto& Tag : Container.Explicit) Hash += GetTypeHash(Tag);
			return Hash;
		}

	private:
		struct FHash
		{
			auto operator()(const FGameplayTag& Tag) const -> size_t { return GetTypeHash(Tag); }
		};
		auto AddParents(const FGameplayTag& Tag) -> void;
		auto RebuildParents() -> void;
		FGameplayTagDictionary Dictionary;
		std::unordered_set<FGameplayTag, FHash> Explicit;
		std::unordered_set<FName> Parents;
	};
}
