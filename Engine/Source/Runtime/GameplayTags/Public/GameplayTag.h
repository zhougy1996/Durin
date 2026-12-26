#pragma once

#include "CoreMinimal.h"
#include "GameplayTagsAPI.h"

namespace Durin::GameplayTags
{
	inline constexpr size_t MaxNameBytes = 255;
	inline constexpr size_t MaxSegments = 32;
	inline constexpr size_t MaxDeclarations = 4096;
	inline constexpr size_t MaxQueryDepth = 32;
	inline constexpr size_t MaxQueryItems = 4096;

	// Validate untrusted text without growing the process name pool.
	GAMEPLAYTAGS_API auto IsValidName(std::string_view Name) -> bool;
}

namespace Durin
{
	class FArchive;
	class FGameplayTagDictionary;

	// Carries its own immutable parent chain, independent of the registration source.
	class FGameplayTag
	{
	public:
		FGameplayTag() = default;
		GAMEPLAYTAGS_API auto Serialize(FArchive& Ar, const FGameplayTagDictionary& Context) -> void;
		auto IsValid() const -> bool { return Node != nullptr; }
		GAMEPLAYTAGS_API auto GetName() const -> FName;
		GAMEPLAYTAGS_API auto GetText() const -> std::string_view;
		GAMEPLAYTAGS_API auto GetParent() const -> FGameplayTag;
		GAMEPLAYTAGS_API auto MatchesTag(const FGameplayTag& Requested) const -> bool;
		auto operator==(const FGameplayTag& Other) const -> bool { return GetName() == Other.GetName(); }
		friend auto GetTypeHash(const FGameplayTag& Tag) -> uint64 { return GetTypeHash(Tag.GetName()); }

	private:
		friend class FGameplayTagsManager;
		struct FNode;
		std::shared_ptr<const FNode> Node;
	};

	// Copyable read-only dictionary. Lookup never interns its argument.
	class FGameplayTagDictionary
	{
	public:
		GAMEPLAYTAGS_API auto Find(std::string_view Name) const -> FGameplayTag;
		GAMEPLAYTAGS_API auto Require(std::string_view Name) const -> std::expected<FGameplayTag, std::string>;
		auto Num() const -> size_t { return Entries->size(); }
		auto SharesVocabulary(const FGameplayTagDictionary& Other) const -> bool { return Entries == Other.Entries; }

	private:
		friend class FGameplayTagsManager;
		using FEntries = std::map<std::string, FGameplayTag, std::less<>>;
		explicit FGameplayTagDictionary(std::shared_ptr<const FEntries> InEntries) : Entries(std::move(InEntries)) {}
		std::shared_ptr<const FEntries> Entries;
	};

	// Single-writer builder. Registration is atomic per batch and stops at Finalize.
	class FGameplayTagsManager
	{
	public:
		GAMEPLAYTAGS_API auto RegisterNativeTags(std::string_view Source, std::span<const std::string_view> Names)
			-> std::expected<void, std::string>;
		GAMEPLAYTAGS_API auto Finalize() -> FGameplayTagDictionary;

	private:
		struct FDeclaration
		{
			std::string Name;
			std::string Source;
			bool bExplicit;
		};
		std::map<std::string, FDeclaration> Declarations;
		size_t ExplicitCount = 0;
		std::shared_ptr<const FGameplayTagDictionary::FEntries> Published;
	};
}
