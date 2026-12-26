#include "GameplayTagQuery.h"

#include "GameplayTagArchive.h"

namespace Durin
{
	using FExpression = FGameplayTagQueryExpression;
	using EOp = EGameplayTagQueryOp;

	struct FGameplayTagQuery::FProgram
	{
		// End is the first instruction outside this subtree. Short-circuiting skips it in one jump.
		struct FInstruction
		{
			EOp Op;
			EGameplayTagMatch Match;
			bool bLeaf;
			size_t FirstTag;
			size_t Count;
			size_t End;
		};
		FGameplayTagDictionary Dictionary;
		std::vector<FInstruction> Code;
		std::vector<FGameplayTag> Tags;

		auto BeginNode(EOp Op, EGameplayTagMatch Match, bool bLeaf, size_t Count, size_t Depth)
			-> std::expected<void, std::string>
		{
			if (Depth > GameplayTags::MaxQueryDepth || Code.size() + Tags.size() >= GameplayTags::MaxQueryItems
				|| Count > GameplayTags::MaxQueryItems - Code.size() - Tags.size() - 1)
				return std::unexpected("Gameplay query exceeds depth or item budget.");
			if (Op > EOp::None || Match > EGameplayTagMatch::Exact
				|| (Match == EGameplayTagMatch::Exact && (!bLeaf || Op == EOp::None)))
				return std::unexpected("Invalid gameplay query operator or match mode.");

			Code.push_back({Op, Match, bLeaf, Tags.size(), Count, 0});
			return {};
		}

		auto LoadNode(FArchive& Ar, size_t Depth) -> void
		{
			EOp Op{};
			EGameplayTagMatch Match{};
			bool Leaf = false;
			uint32 Count = 0;
			Ar << Op << Match << Leaf << Count;
			if (Ar.IsError()) return;
			const auto Index = Code.size();
			if (auto Result = BeginNode(Op, Match, Leaf, Count, Depth); !Result)
			{
				Ar.SetError(Result.error());
				return;
			}
			for (uint32 I = 0; I < Count && !Ar.IsError(); ++I)
			{
				if (Leaf) GameplayTags::TransferName(Ar, Dictionary, Tags.emplace_back());
				else LoadNode(Ar, Depth + 1);
			}
			Code[Index].End = Code.size();
		}

		auto Emit(const FExpression& Expr, size_t Depth) -> std::expected<void, std::string>
		{
			const auto* Leaf = std::get_if<FExpression::FTags>(&Expr.Operands);
			const auto Count = Leaf ? Leaf->size() : std::get<FExpression::FChildren>(Expr.Operands).size();
			const auto Index = Code.size();
			if (auto Result = BeginNode(Expr.Op, Expr.Match, Leaf != nullptr, Count, Depth); !Result) return Result;
			if (Leaf)
			{
				for (const auto& Tag : *Leaf)
				{
					auto Local = Dictionary.Require(Tag.GetText());
					if (!Local) return std::unexpected(Local.error());
					Tags.push_back(*Local);
				}
			}
			else
			{
				for (const auto& Child : std::get<FExpression::FChildren>(Expr.Operands))
					if (auto Result = Emit(Child, Depth + 1); !Result) return Result;
			}
			Code[Index].End = Code.size();
			return {};
		}

		auto Evaluate(size_t Index, const FGameplayTagContainer& Facts) const -> bool
		{
			const auto& Node = Code[Index];
			size_t Child = Index + 1;
			for (size_t I = 0; I < Node.Count; ++I)
			{
				const bool Hit = Node.bLeaf ? Facts.HasTag(Tags[Node.FirstTag + I], Node.Match) : Evaluate(Child, Facts);
				if (Node.Op == EOp::All && !Hit) return false;
				if (Node.Op != EOp::All && Hit) return Node.Op == EOp::Any;
				if (!Node.bLeaf) Child = Code[Child].End;
			}
			return Node.Op != EOp::Any;
		}
	};

	auto FGameplayTagQuery::Build(const FGameplayTagDictionary& Dictionary, const FExpression& Root)
		-> std::expected<FGameplayTagQuery, std::string>
	{
		auto Program = std::make_shared<FProgram>(Dictionary);
		if (auto Result = Program->Emit(Root, 1); !Result) return std::unexpected(Result.error());
		FGameplayTagQuery Query;
		Query.Program = std::move(Program);
		return Query;
	}

	auto FGameplayTagQuery::Serialize(FArchive& Ar, const FGameplayTagDictionary& Context) -> void
	{
		if (!GameplayTags::BeginValue(Ar)) return;
		bool HasRoot = !IsEmpty();
		Ar << HasRoot;
		if (Ar.IsError()) return;
		if (!HasRoot)
		{
			if (Ar.IsLoading()) Program.reset();
			return;
		}
		if (Ar.IsLoading())
		{
			auto Loaded = std::make_shared<FProgram>(Context);
			Loaded->LoadNode(Ar, 1);
			if (!Ar.IsError()) Program = std::move(Loaded);
			return;
		}

		// Preorder logical expressions only. Reconstruct jumps and tag offsets on load.
		for (auto Node : Program->Code)
		{
			uint32 Count = static_cast<uint32>(Node.Count);
			Ar << Node.Op << Node.Match << Node.bLeaf << Count;
			if (Ar.IsError()) return;
			if (!Node.bLeaf) continue;
			for (size_t I = 0; I < Node.Count; ++I)
			{
				auto Tag = Program->Tags[Node.FirstTag + I];
				GameplayTags::TransferName(Ar, Context, Tag);
				if (Ar.IsError()) return;
			}
		}
	}

	auto FGameplayTagQuery::UsesDictionary(const FGameplayTagDictionary& Dictionary) const -> bool
	{
		return Program && Program->Dictionary.SharesVocabulary(Dictionary);
	}

	auto FGameplayTagQuery::Matches(const FGameplayTagContainer& Facts) const -> bool
	{
		return UsesDictionary(Facts.GetDictionary()) && Program->Evaluate(0, Facts);
	}
}
