#include "GameplayTag.h"
#include "Misc/StringHelper.h"

namespace Durin::GameplayTags
{
	static_assert(MaxNameBytes < FName::MaxSize);

	auto IsValidName(std::string_view Name) -> bool
	{
		if (Name.size() > MaxNameBytes) return false;
		size_t Depth = 0;
		for (;;)
		{
			const auto Dot = Name.find('.');
			const auto Part = Name.substr(0, Dot);
			if (Part.empty() || ++Depth > MaxSegments || Part.find_first_not_of(
				"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != std::string_view::npos)
				return false;
			if (Part.size() == 4 && std::ranges::equal(Part, std::string_view("none"), {},
				StringUtils::ToLowerAscii)) return false;
			if (Dot == Name.npos) return true;
			Name.remove_prefix(Dot + 1);
		}
	}
}

namespace Durin
{
	struct FGameplayTag::FNode
	{
		FName Name;
		std::string Text;
		FGameplayTag Parent;
	};

	auto FGameplayTag::GetName() const -> FName
	{
		return Node ? Node->Name : FName{};
	}

	auto FGameplayTag::GetText() const -> std::string_view
	{
		return Node ? std::string_view(Node->Text) : std::string_view{};
	}

	auto FGameplayTag::GetParent() const -> FGameplayTag
	{
		return Node ? Node->Parent : FGameplayTag{};
	}

	auto FGameplayTag::MatchesTag(const FGameplayTag& Requested) const -> bool
	{
		for (auto* Current = Node.get(); Current; Current = Current->Parent.Node.get())
			if (Current->Name == Requested.GetName()) return true;
		return false;
	}

	auto FGameplayTagDictionary::Find(std::string_view Name) const -> FGameplayTag
	{
		if (Name.size() > GameplayTags::MaxNameBytes) return {};
		const auto It = Entries->find(StringUtils::FoldAscii(Name));
		return It == Entries->end() ? FGameplayTag{} : It->second;
	}

	auto FGameplayTagDictionary::Require(std::string_view Name) const -> std::expected<FGameplayTag, std::string>
	{
		if (auto Tag = Find(Name); Tag.IsValid()) return Tag;
		return std::unexpected("Unknown gameplay tag: " + std::string(Name.substr(0, GameplayTags::MaxNameBytes)));
	}

	auto FGameplayTagsManager::RegisterNativeTags(std::string_view Source, std::span<const std::string_view> Names)
		-> std::expected<void, std::string>
	{
		if (Published) return std::unexpected("Gameplay tags already finalized.");
		if (Source.empty() || Source.size() > GameplayTags::MaxNameBytes || Names.size() > GameplayTags::MaxDeclarations)
			return std::unexpected("Invalid gameplay tag source or oversized registration batch.");

		decltype(Declarations) Pending;
		size_t Count = ExplicitCount;
		for (auto Name : Names)
		{
			if (!GameplayTags::IsValidName(Name))
				return std::unexpected(std::string(Source) + ": invalid tag " + std::string(Name.substr(0, GameplayTags::MaxNameBytes)));
			for (size_t End = Name.find('.'); ; End = Name.find('.', End + 1))
			{
				const auto Prefix = Name.substr(0, End);
				const auto Key = StringUtils::FoldAscii(Prefix);
				auto It = Pending.find(Key);
				if (It == Pending.end())
				{
					const auto Old = Declarations.find(Key);
					It = Pending.emplace(Key, Old == Declarations.end()
						? FDeclaration{std::string(Prefix), std::string(Source), false} : Old->second).first;
				}
				auto& Entry = It->second;
				if (Entry.Name != Prefix)
					return std::unexpected(Entry.Source + ": " + Entry.Name + " conflicts with " + std::string(Source) + ": " + std::string(Prefix));
				if (End == Name.npos)
				{
					if (!Entry.bExplicit && ++Count > GameplayTags::MaxDeclarations)
						return std::unexpected(std::string(Source) + ": too many gameplay tags.");
					Entry.bExplicit = true;
					break;
				}
			}
		}
		for (auto& [Key, Entry] : Pending) Declarations.insert_or_assign(Key, std::move(Entry));
		ExplicitCount = Count;
		return {};
	}

	auto FGameplayTagsManager::Finalize() -> FGameplayTagDictionary
	{
		if (!Published)
		{
			auto Entries = std::make_shared<FGameplayTagDictionary::FEntries>();
			for (const auto& [Key, Entry] : Declarations)
			{
				const auto Dot = Key.rfind('.');
				const auto Parent = Dot == Key.npos ? FGameplayTag{} : Entries->at(Key.substr(0, Dot));
				auto& Tag = (*Entries)[Key];
				Tag.Node = std::make_shared<FGameplayTag::FNode>(FName(Entry.Name), Entry.Name, Parent);
			}
			Published = std::move(Entries);
			Declarations.clear();
		}
		return FGameplayTagDictionary(Published);
	}
}
