#include "GameplayTag.h"
#include "GameplayTagContainer.h"
#include "GameplayTagQuery.h"
#include "Serialization/Archive.h"

#include <gtest/gtest.h>

namespace Durin
{
	TEST(FGameplayTagNameTests, ValidatesNativeNamesBeforeInterning)
	{
		for (auto Name : {"A", "Damage.Fire_0", "damage.Fire_01", "A.1", "_", "NoneSuch"})
			EXPECT_TRUE(GameplayTags::IsValidName(Name)) << Name;
		const auto Before = GetNamePoolStats().CreatedEntries;
		for (auto Name : {"", ".Fire", "A.", "A..B", " A", "A B", "A-B", "A/B", "None", "Tag.nOnE.X", "A.火"})
			EXPECT_FALSE(GameplayTags::IsValidName(Name)) << Name;
		EXPECT_FALSE(GameplayTags::IsValidName(std::string_view("A\0B", 3)));
		EXPECT_EQ(GetNamePoolStats().CreatedEntries, Before);
	}

	TEST(FGameplayTagNameTests, BoundsNamesAndHierarchyDepth)
	{
		EXPECT_TRUE(GameplayTags::IsValidName(std::string(255, 'x')));
		EXPECT_FALSE(GameplayTags::IsValidName(std::string(256, 'x')));
		std::string Deep = "X";
		for (int I = 1; I < 32; ++I) Deep += ".X";
		EXPECT_TRUE(GameplayTags::IsValidName(Deep));
		EXPECT_FALSE(GameplayTags::IsValidName(Deep + ".X"));
	}

	namespace
	{
		auto Dictionary(std::initializer_list<std::string_view> Names) -> FGameplayTagDictionary
		{
			FGameplayTagsManager Manager;
			EXPECT_TRUE(Manager.RegisterNativeTags("Tests", Names));
			return Manager.Finalize();
		}
	}

	TEST(FGameplayTagDictionaryTests, CanonicalAncestorsAndNumbersSurviveBuilderLifetime)
	{
		const auto A = Dictionary({"Damage.Fire_0.Burn", "Damage", "Damage.Fire_01", "Damage.Fire_1"});
		const auto B = Dictionary({"Damage.Fire_1", "Damage.Fire_01", "Damage", "Damage.Fire_0.Burn"});
		EXPECT_EQ(A.Num(), 5u);
		auto Burn = A.Find("damage.FIRE_0.burn");
		EXPECT_EQ(Burn.GetText(), "Damage.Fire_0.Burn");
		EXPECT_EQ(Burn.GetParent(), B.Find("Damage.Fire_0"));
		EXPECT_NE(A.Find("Damage.Fire_01"), A.Find("Damage.Fire_1"));
		EXPECT_EQ(GetTypeHash(Burn), GetTypeHash(B.Find(Burn.GetText())));
		EXPECT_TRUE(Burn.MatchesTag(B.Find("Damage")));
		EXPECT_FALSE(A.Find("Damage").MatchesTag(Burn));
		EXPECT_FALSE(FGameplayTag{}.MatchesTag({}));
		EXPECT_FALSE(Burn.MatchesTag({}));
		auto Detached = Dictionary({"Other.Fact"}).Find("Other.Fact");
		EXPECT_EQ(Detached.GetParent().GetText(), "Other");
	}

	TEST(FGameplayTagDictionaryTests, RejectsConflictingBatchesWithoutPartialPublication)
	{
		FGameplayTagsManager Manager;
		{
			std::string Name = "Ability.Move.Dash";
			const std::string_view Tags[] = {Name, Name};
			ASSERT_TRUE(Manager.RegisterNativeTags("Base", Tags));
		}
		const std::string_view BadNames[] = {"Transient", "Invalid..Name"};
		EXPECT_FALSE(Manager.RegisterNativeTags("Extension", BadNames));
		const std::string_view Bad[] = {"Unrelated", "Ability.move.Fly"};
		auto Error = Manager.RegisterNativeTags("Extension", Bad);
		ASSERT_FALSE(Error);
		EXPECT_NE(Error.error().find("Base"), std::string::npos);
		EXPECT_NE(Error.error().find("Extension"), std::string::npos);
		const std::string_view More[] = {"Ability.Move", "Ability.Move.Dash"};
		EXPECT_TRUE(Manager.RegisterNativeTags("Extra", More));
		auto Tags = Manager.Finalize();
		EXPECT_EQ(Tags.Num(), 3u);
		EXPECT_FALSE(Tags.Find("Unrelated").IsValid());
		EXPECT_FALSE(Manager.RegisterNativeTags("Late", More));
		EXPECT_EQ(Manager.Finalize().Num(), Tags.Num());
		const auto Before = GetNamePoolStats().CreatedEntries;
		EXPECT_FALSE(Tags.Require("NotRegistered.NeverInternMe"));
		EXPECT_EQ(GetNamePoolStats().CreatedEntries, Before);
	}

	TEST(FGameplayTagDictionaryTests, LimitsDistinctDeclarationsAndBatchSize)
	{
		FGameplayTagsManager Manager;
		std::vector<std::string> Storage;
		for (int I = 0; I < 4096; ++I) Storage.push_back("Key" + std::to_string(I));
		std::vector<std::string_view> Tags(Storage.begin(), Storage.end());
		ASSERT_TRUE(Manager.RegisterNativeTags("Many", Tags));
		const std::string_view Extra[] = {"NewKey"};
		EXPECT_FALSE(Manager.RegisterNativeTags("More", Extra));
		Tags.push_back(Tags.front());
		EXPECT_FALSE(Manager.RegisterNativeTags("Large", Tags));
		EXPECT_EQ(Manager.Finalize().Num(), 4096u);
	}

	TEST(FGameplayTagDictionaryTests, IndependentDictionariesSupportConcurrentReaders)
	{
		auto A = Dictionary({"Inventory.Keys"});
		auto B = Dictionary({"State.Dead"});
		auto Read = [A, B] {
			for (int I = 0; I < 1000; ++I)
				if (!A.Find("inventory.keys").MatchesTag(A.Find("Inventory")) || B.Find("Inventory").IsValid())
					return false;
			return true;
		};
		auto Worker = std::async(std::launch::async, Read);
		EXPECT_TRUE(Read());
		EXPECT_TRUE(Worker.get());
	}

	TEST(FGameplayTagContainerTests, LeafPromotionAndExplicitParentsHaveIndependentSemantics)
	{
		const auto D = Dictionary({"Damage.Fire.Burn", "Damage.Fire.Heat", "Damage.Fir"});
		const auto Fire = D.Find("Damage.Fire");
		const auto Burn = D.Find("Damage.Fire.Burn");
		const auto Heat = D.Find("Damage.Fire.Heat");
		const auto Exact = EGameplayTagMatch::Exact;
		FGameplayTagContainer Held(D), Required(D);
		EXPECT_FALSE(Held.HasAny(Required));
		EXPECT_TRUE(Held.HasAll(Required, Exact));
		EXPECT_FALSE(Held.AddTag({}));
		EXPECT_FALSE(Held.AddLeafTag(Dictionary({"Unknown"}).Find("Unknown")));
		ASSERT_TRUE(Held.AddTag(Fire));
		ASSERT_TRUE(Required.AddTag(Fire));
		ASSERT_TRUE(Held.AddLeafTag(Burn));
		EXPECT_TRUE(Held.AddLeafTag(Burn));
		EXPECT_FALSE(Held.AddLeafTag(Fire));
		EXPECT_FALSE(Held.HasTag(D.Find("Damage.Fir")));
		EXPECT_TRUE(Held.HasAll(Required));
		EXPECT_FALSE(Held.HasAny(Required, Exact));
		EXPECT_TRUE(Held.AddTag(Heat));
		EXPECT_FALSE(Held.AddTag(Heat));
		EXPECT_TRUE(Held.RemoveTag(Burn));
		EXPECT_TRUE(Held.HasTag(Fire));
		EXPECT_TRUE(Held.AddTag(Fire));
		EXPECT_TRUE(Held.RemoveTag(Heat));
		EXPECT_EQ(Held, Required);
		EXPECT_FALSE(Held.HasTag(Burn));
		EXPECT_TRUE(Held.RemoveTag(Fire));
		EXPECT_FALSE(Held.HasTag(D.Find("Damage")));
	}

	TEST(FGameplayTagContainerTests, EveryExplicitSubsetMatchesSegmentReference)
	{
		const auto D = Dictionary({"A.B.C", "A.B.D", "A.BB", "X"});
		const std::string_view Names[] = {"A", "A.B", "A.B.C", "A.B.D", "A.BB", "X"};
		for (unsigned Mask = 0; Mask < 64; ++Mask)
		{
			FGameplayTagContainer Held(D), Reverse(D);
			for (unsigned I = 0; I < 6; ++I)
			{
				if (Mask & (1u << I)) Held.AddTag(D.Find(Names[I]));
				if (Mask & (1u << (5 - I))) Reverse.AddTag(D.Find(Names[5 - I]));
			}
			EXPECT_EQ(Held, Reverse);
			EXPECT_EQ(GetTypeHash(Held), GetTypeHash(Reverse));
			auto Check = [&](unsigned Bits) {
				for (unsigned I = 0; I < 6; ++I)
				{
					bool Matches = false;
					for (unsigned J = 0; J < 6; ++J)
						if ((Bits & (1u << J)) && (I == J || Names[J].starts_with(std::string(Names[I]) + ".")))
							Matches = true;
					EXPECT_EQ(Held.HasTag(D.Find(Names[I])), Matches);
					EXPECT_EQ(Held.HasTag(D.Find(Names[I]), EGameplayTagMatch::Exact), bool(Bits & (1u << I)));
				}
			};
			Check(Mask);
			auto Copy = Held;
			for (unsigned I = 0; I < 6; ++I)
			{
				Held.RemoveTag(D.Find(Names[I]));
				Check(Mask & ~((2u << I) - 1));
			}
			EXPECT_EQ(Copy, Reverse);
			Copy.Reset();
			EXPECT_EQ(Copy, Held);
			EXPECT_FALSE(Copy.HasTag(D.Find("A")));
		}
	}

	namespace
	{
		using FExpr = FGameplayTagQueryExpression;
		using EOp = EGameplayTagQueryOp;
		using FTags = FExpr::FTags;
		using FGroup = FExpr::FChildren;
		constexpr auto ExactMatch = EGameplayTagMatch::Exact;

		auto ReferenceMatch(const FExpr& Expr, const FGameplayTagContainer& Facts) -> bool
		{
			size_t Hits = 0;
			size_t Count = 0;
			if (const auto* Tags = std::get_if<FTags>(&Expr.Operands))
			{
				for (const auto& Tag : *Tags) Hits += Facts.HasTag(Tag, Expr.Match);
				Count = Tags->size();
			}
			else
			{
				const auto& Group = std::get<FGroup>(Expr.Operands);
				for (const auto& Child : Group) Hits += ReferenceMatch(Child, Facts);
				Count = Group.size();
			}
			if (Expr.Op == EOp::Any) return Hits > 0;
			if (Expr.Op == EOp::All) return Hits == Count;
			return Hits == 0;
		}
	}

	TEST(FGameplayTagQueryTests, EmptyRootAndEmptyOperandsDiffer)
	{
		auto D = Dictionary({"Key"});
		FGameplayTagContainer Facts(D);
		for (int I = 0; I < 2; ++I)
		{
			EXPECT_FALSE(FGameplayTagQuery{}.Matches(Facts));
			for (auto Op : {EOp::Any, EOp::All, EOp::None})
			{
				for (const auto& Expr : {FExpr{Op, FTags{}}, FExpr{Op, FGroup{}}})
				{
					auto Query = FGameplayTagQuery::Build(D, Expr);
					ASSERT_TRUE(Query);
					EXPECT_EQ(Query->Matches(Facts), Op != EOp::Any);
				}
			}
			Facts.AddTag(D.Find("Key"));
		}
	}

	TEST(FGameplayTagQueryTests, ReusesKeyRuleAcrossPlayersAndRejectsHiddenUnknowns)
	{
		auto D = Dictionary({"Equipment.Key.Brass", "State.Disabled.Stunned"});
		auto Rule = FExpr{EOp::All, FGroup{
			{EOp::Any, FTags{D.Find("Equipment.Key")}},
			{EOp::None, FTags{D.Find("State.Disabled")}}}};
		auto Query = FGameplayTagQuery::Build(D, Rule);
		ASSERT_TRUE(Query);
		FGameplayTagContainer A(D), B(D);
		A.AddTag(D.Find("Equipment.Key.Brass"));
		EXPECT_TRUE(Query->Matches(A));
		EXPECT_FALSE(Query->Matches(B));
		A.AddTag(D.Find("State.Disabled.Stunned"));
		EXPECT_FALSE(Query->Matches(A));
		A.RemoveTag(D.Find("State.Disabled.Stunned"));
		EXPECT_TRUE(Query->Matches(A));
		auto Foreign = Dictionary({"Other"});
		FExpr Invalid{EOp::Any, FGroup{{EOp::All, FTags{}}, {EOp::Any, FTags{Foreign.Find("Other")}}}};
		EXPECT_FALSE(FGameplayTagQuery::Build(D, Invalid));
		EXPECT_FALSE(FGameplayTagQuery::Build(D, {EOp::Any, FGroup{}, ExactMatch}));
		EXPECT_FALSE(FGameplayTagQuery::Build(D, {EOp::All, FTags{{}}}));
		EXPECT_FALSE(FGameplayTagQuery::Build(D, {EOp::None, FTags{}})->Matches(FGameplayTagContainer(Foreign)));
	}

	TEST(FGameplayTagQueryTests, NestedShortCircuitsMatchCountingOracle)
	{
		const auto D = Dictionary({"A.B", "A.C", "D"});
		const auto A = D.Find("A"), B = D.Find("A.B"), C = D.Find("A.C"), Other = D.Find("D");
		for (auto Root : {EOp::All, EOp::Any, EOp::None})
		for (auto Inner : {EOp::All, EOp::Any, EOp::None})
		{
			FExpr Expr{Root, FGroup{
				{Inner, FGroup{{EOp::Any, FTags{B, B}}, {EOp::All, FTags{A, C}, ExactMatch}}},
				{EOp::None, FGroup{{EOp::Any, FTags{A}, ExactMatch}}},
				{EOp::All, FTags{A, Other}}}};
			auto Query = FGameplayTagQuery::Build(D, Expr);
			ASSERT_TRUE(Query);
			for (unsigned Bits = 0; Bits < 16; ++Bits)
			{
				FGameplayTagContainer Facts(D);
				unsigned Bit = 1;
				for (const auto& Tag : {A, B, C, Other})
				{
					if (Bits & Bit) Facts.AddTag(Tag);
					Bit <<= 1;
				}
				EXPECT_EQ(Query->Matches(Facts), ReferenceMatch(Expr, Facts));
			}
		}
	}

	TEST(FGameplayTagQueryTests, EnforcesDepthAndTotalItemBudget)
	{
		auto D = Dictionary({"A"});
		FExpr Root{EOp::Any, FTags{D.Find("A")}};
		for (int I = 1; I < 32; ++I) Root = FExpr{EOp::All, FGroup{Root}};
		EXPECT_TRUE(FGameplayTagQuery::Build(D, Root));
		EXPECT_FALSE(FGameplayTagQuery::Build(D, {EOp::All, FGroup{Root}}));
		EXPECT_TRUE(FGameplayTagQuery::Build(D, {EOp::Any, FTags(4095, D.Find("A"))}));
		EXPECT_FALSE(FGameplayTagQuery::Build(D, {EOp::Any, FTags(4096, D.Find("A"))}));
	}

	namespace
	{
		template<typename T>
		auto SaveValue(T& Value, const FGameplayTagDictionary& Context) -> FByteBuffer
		{
			FByteBuffer Bytes;
			FCanonicalMemoryWriter Writer(Bytes);
			Value.Serialize(Writer, Context);
			EXPECT_FALSE(Writer.IsError()) << Writer.GetError();
			return Bytes;
		}

		template<typename T>
		auto LoadValue(T& Value, const FGameplayTagDictionary& Context, FByteView Bytes) -> bool
		{
			FCanonicalMemoryReader Reader(Bytes);
			Value.Serialize(Reader, Context);
			return !Reader.IsError() && RequireArchiveEnd(Reader);
		}
	}

	TEST(FGameplayTagArchiveTests, PreservesCanonicalValuesAcrossIndependentDictionaries)
	{
		auto A = Dictionary({"Key.Brass", "State.Stunned", "Key.Iron"});
		auto B = Dictionary({"Key.Iron", "Key.Brass", "State.Stunned"});
		auto Single = A.Find("key.brass");
		FGameplayTag Loaded;
		ASSERT_TRUE(LoadValue(Loaded, B, SaveValue(Single, A)));
		EXPECT_EQ(Loaded.GetText(), "Key.Brass");
		EXPECT_EQ(Loaded.GetParent(), B.Find("Key"));
		FGameplayTagContainer Held(A), Reversed(B);
		Held.AddTag(Single);
		Held.AddTag(A.Find("Key.Iron"));
		Reversed.AddTag(B.Find("Key.Iron"));
		Reversed.AddTag(Loaded);
		const auto Bytes = SaveValue(Held, A);
		EXPECT_EQ(Bytes, SaveValue(Reversed, B));
		FGameplayTagContainer Copy(B);
		ASSERT_TRUE(LoadValue(Copy, B, Bytes));
		EXPECT_EQ(Copy, Held);
		EXPECT_TRUE(Copy.HasTag(B.Find("Key")));
		EXPECT_FALSE(Copy.HasTag(B.Find("Key"), ExactMatch));

		auto Rule = FGameplayTagQuery::Build(A, {EOp::All, FGroup{
			{EOp::Any, FTags{A.Find("Key")}},
			{EOp::None, FGroup{{EOp::All, FTags{A.Find("State.Stunned")}, ExactMatch}}}}});
		ASSERT_TRUE(Rule);
		const auto QueryBytes = SaveValue(*Rule, A);
		FGameplayTagQuery Restored;
		ASSERT_TRUE(LoadValue(Restored, B, QueryBytes));
		EXPECT_EQ(SaveValue(Restored, B), QueryBytes);
		EXPECT_TRUE(Restored.Matches(Copy));
		Copy.AddTag(B.Find("State.Stunned"));
		EXPECT_FALSE(Restored.Matches(Copy));
	}

	TEST(FGameplayTagArchiveTests, DistinguishesAbsentValuesFromEmptyExpressions)
	{
		auto D = Dictionary({"Tag"});
		FGameplayTag Missing;
		auto Present = D.Find("Tag");
		ASSERT_TRUE(LoadValue(Present, D, SaveValue(Missing, D)));
		EXPECT_FALSE(Present.IsValid());
		FGameplayTagQuery Empty, Loaded;
		auto All = FGameplayTagQuery::Build(D, {EOp::All, FGroup{}});
		ASSERT_TRUE(All);
		ASSERT_TRUE(LoadValue(Loaded, D, SaveValue(*All, D)));
		EXPECT_TRUE(Loaded.Matches(FGameplayTagContainer(D)));
		ASSERT_TRUE(LoadValue(Loaded, D, SaveValue(Empty, D)));
		EXPECT_TRUE(Loaded.IsEmpty());
	}

	TEST(FGameplayTagArchiveTests, MalformedNamesAndContainersLeavePriorValuesIntact)
	{
		auto D = Dictionary({"A", "B", "C"});
		auto A = D.Find("A");
		auto B = D.Find("B");
		auto TagBytes = SaveValue(B, D);
		TagBytes.back() = std::byte{'b'};
		EXPECT_FALSE(LoadValue(A, D, TagBytes));
		EXPECT_EQ(A.GetText(), "A");
		FGameplayTagContainer Value(D), Prior(D);
		Value.AddTag(A);
		Value.AddTag(B);
		Prior.AddTag(D.Find("C"));
		const auto Bytes = SaveValue(Value, D);
		for (size_t I = 0; I < Bytes.size(); ++I)
			EXPECT_FALSE(LoadValue(Prior, D, FByteView(Bytes).first(I)));
		auto Invalid = Bytes;
		Invalid.back() = std::byte{'A'};
		EXPECT_FALSE(LoadValue(Prior, D, Invalid));
		Invalid = Bytes;
		Invalid[1] = std::byte{4};
		EXPECT_FALSE(LoadValue(Prior, D, Invalid));
		Invalid = Bytes;
		std::swap(Invalid[13], Invalid.back()); // Reverse the two one-byte names.
		EXPECT_FALSE(LoadValue(Prior, D, Invalid));
		EXPECT_EQ(Prior.GetExplicitTags().size(), 1u);
		EXPECT_TRUE(Prior.HasTag(D.Find("C")));
	}

	TEST(FGameplayTagArchiveTests, RejectsInvalidQueriesWithoutWeakeningRules)
	{
		auto D = Dictionary({"Key", "Forbidden"});
		auto Smaller = Dictionary({"Key"});
		auto Rule = FGameplayTagQuery::Build(D, {EOp::None, FTags{D.Find("Forbidden")}});
		ASSERT_TRUE(Rule);
		auto Prior = FGameplayTagQuery::Build(Smaller, {EOp::Any, FTags{Smaller.Find("Key")}});
		ASSERT_TRUE(Prior);
		const auto Bytes = SaveValue(*Rule, D);
		const auto Original = SaveValue(*Prior, Smaller);
		EXPECT_FALSE(LoadValue(*Prior, Smaller, Bytes));
		for (size_t I = 0; I < Bytes.size(); ++I)
			EXPECT_FALSE(LoadValue(*Prior, D, FByteView(Bytes).first(I)));
		// Version, operation, match, leaf flag and high count byte in the v1 root.
		for (size_t Offset : {0, 2, 3, 4, 8})
		{
			auto Bad = Bytes;
			Bad[Offset] = std::byte{255};
			EXPECT_FALSE(LoadValue(*Prior, D, Bad));
		}
		// A valid prefix never makes a malformed expression safe to publish.
		FByteBuffer Deep;
		FCanonicalMemoryWriter Writer(Deep);
		uint8 Version = 1;
		bool Present = true;
		Writer << Version << Present;
		for (int I = 0; I < 33; ++I)
		{
			auto Op = EOp::All;
			auto Match = EGameplayTagMatch::Hierarchical;
			bool Leaf = I == 32;
			uint32 Count = Leaf ? 0 : 1;
			Writer << Op << Match << Leaf << Count;
		}
		ASSERT_FALSE(Writer.IsError());
		EXPECT_FALSE(LoadValue(*Prior, D, Deep));
		EXPECT_EQ(SaveValue(*Prior, Smaller), Original);
		FGameplayTagContainer Held(Smaller);
		Held.AddTag(Smaller.Find("Key"));
		EXPECT_TRUE(Prior->Matches(Held));
	}
}
