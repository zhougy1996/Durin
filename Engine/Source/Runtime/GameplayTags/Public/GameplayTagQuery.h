#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"

namespace Durin
{
	enum class EGameplayTagQueryOp : uint8 { Any = 0, All = 1, None = 2 };

	// A leaf tests tag names. A group applies the same logic to child expressions.
	struct FGameplayTagQueryExpression
	{
		using FTags = std::vector<FGameplayTag>;
		using FChildren = std::vector<FGameplayTagQueryExpression>;

		EGameplayTagQueryOp Op = EGameplayTagQueryOp::Any;
		std::variant<FTags, FChildren> Operands;
		EGameplayTagMatch Match = EGameplayTagMatch::Hierarchical;
	};

	// Compiles validated operands once. A default query has no root and never matches.
	class FGameplayTagQuery
	{
	public:
		GAMEPLAYTAGS_API static auto Build(const FGameplayTagDictionary& Dictionary, const FGameplayTagQueryExpression& Root)
			-> std::expected<FGameplayTagQuery, std::string>;
		GAMEPLAYTAGS_API auto UsesDictionary(const FGameplayTagDictionary& Dictionary) const -> bool;
		GAMEPLAYTAGS_API auto Matches(const FGameplayTagContainer& Facts) const -> bool;
		GAMEPLAYTAGS_API auto Serialize(FArchive& Ar, const FGameplayTagDictionary& Context) -> void;
		auto IsEmpty() const -> bool { return !Program; }

	private:
		struct FProgram;
		std::shared_ptr<const FProgram> Program;
	};
}
