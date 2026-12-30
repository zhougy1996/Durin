#include "Misc/Name.h"
#include "Misc/NameIndex.h"
#include "IO/PackageId.h"

#include <gtest/gtest.h>
#include <barrier>

namespace
{
	TEST(FNameTests, ConcurrentInterningPreservesIdentityAndDisplaySpelling)
	{
		std::array<std::vector<Durin::FName>, 4> Results;
		std::barrier Start(static_cast<std::ptrdiff_t>(Results.size()));
		std::vector<std::jthread> Writers;
		for (size_t Writer = 0; Writer < Results.size(); ++Writer)
		{
			Writers.emplace_back([&, Writer] {
				Start.arrive_and_wait();
				for (int Index = 0; Index < 512; ++Index)
				{
					const auto Base = (Writer % 2 ? "ConcurrentName" : "concurrentname") + std::to_string(Index);
					Results[Writer].emplace_back(Base + "_7");
				}
			});
		}
		const auto Snapshot = Durin::GetNamePoolStats();
		EXPECT_LE(Snapshot.UsedBytes, Snapshot.AllocatedBytes);
		for (auto& Writer : Writers) Writer.join();
		EXPECT_GE(Durin::GetNamePoolStats().NameCount, Snapshot.NameCount);

		for (size_t Index = 0; Index < Results.front().size(); ++Index)
		{
			const auto Base = "ConcurrentName" + std::to_string(Index);
			const Durin::FName Expected(Base, 7);
			EXPECT_NE(Expected, Durin::FName(Base, 8));
			for (size_t Writer = 0; Writer < Results.size(); ++Writer)
			{
				const auto& Name = Results[Writer][Index];
				EXPECT_EQ(Name, Expected);
				EXPECT_EQ(Name.ToString(), (Writer % 2 ? Base : "concurrentname" + std::to_string(Index)) + "_7");
			}
		}
	}

	TEST(FNameTests, CountsBaseNamesOnceAcrossCaseAndSuffixVariants)
	{
		const auto Before = Durin::GetNamePoolStats();
		const auto Base = "PoolCount" + std::to_string(Before.NameCount);
		const Durin::FName First(Base);
		const Durin::FName Variant("poolcount" + std::to_string(Before.NameCount) + "_2");
		EXPECT_NE(First, Variant);
		const auto After = Durin::GetNamePoolStats();
		EXPECT_EQ(After.NameCount, Before.NameCount + 1);
		EXPECT_GT(After.UsedBytes, Before.UsedBytes);
		EXPECT_LE(After.UsedBytes, After.AllocatedBytes);
	}

	TEST(FNameTests, RetainsViewsAndRoundTripsAfterBulkInsertion)
	{
		const Durin::FName Original("BeforeBulkInsertion_12");
		const auto View = Original.GetPlainNameView();
		std::vector<Durin::FName> Stored;
		for (int Index = 0; Index < 4096; ++Index)
			Stored.emplace_back("BulkName" + std::to_string(Index));

		EXPECT_EQ(View, "BeforeBulkInsertion");
		EXPECT_EQ(Original.ToString(), "BeforeBulkInsertion_12");
		for (size_t Index = 0; Index < Stored.size(); ++Index)
		{
			const auto Text = "BulkName" + std::to_string(Index);
			EXPECT_EQ(Stored[Index].ToString(), Text);
			EXPECT_EQ(Stored[Index], Durin::FName(Text));
		}
	}

	TEST(FNameTests, CanonicalizesNoneAndExplicitOrDetectedNumbers)
	{
		const Durin::FName DefaultName;
		const Durin::FName LiteralNone("None");
		const Durin::FName FirstOrdinaryName("FirstOrdinaryName");

		EXPECT_TRUE(DefaultName.IsNone());
		EXPECT_EQ(DefaultName.ToString(), "None");
		EXPECT_TRUE(LiteralNone.IsNone());
		EXPECT_FALSE(FirstOrdinaryName.IsNone());

		const Durin::FName CStringName("Foo", 3);
		const Durin::FName StringViewName(std::string_view("Foo"), 3);
		EXPECT_EQ(CStringName.ToString(), "Foo_3");
		EXPECT_EQ(CStringName.GetNumber(), 4U);
		EXPECT_EQ(CStringName, StringViewName);
		EXPECT_EQ(CStringName.ToString(), StringViewName.ToString());
		const Durin::FName DetectedName("Foo_3");
		EXPECT_EQ(DetectedName, CStringName);
		EXPECT_EQ(DetectedName.GetNumber(), CStringName.GetNumber());
		EXPECT_EQ(DetectedName.ToString(), CStringName.ToString());

		const Durin::FName UnnumberedName("Foo", -1);
		EXPECT_EQ(UnnumberedName.ToString(), "Foo");
		EXPECT_EQ(UnnumberedName.GetNumber(), 0U);
	}

	TEST(FNameTests, RebuildsDisplaySpellingAndInternalNumberIndependently)
	{
		using Durin::FName;
		const FName Parsed("Actor_3");
		const auto Literal = FName::TryCreateFromPlainName("Actor_3", 0);
		const auto Numbered = FName::TryCreateFromPlainName("aCTOR", Parsed.GetNumber());
		ASSERT_TRUE(Literal && Numbered);
		EXPECT_EQ(Literal->ToString(), Parsed.ToString());
		EXPECT_NE(*Literal, Parsed);
		EXPECT_EQ(Literal->GetPlainNameView(), "Actor_3");
		EXPECT_EQ(*Numbered, Parsed);
		EXPECT_EQ(Numbered->ToString(), "aCTOR_3");
		EXPECT_EQ(FName::TryCreateFromPlainName("None", 0), FName{});
		EXPECT_EQ(FName::TryCreateFromPlainName("Actor_3", 1), FName("Actor_3", 0));
	}

	TEST(FNameTests, RejectsInvalidSerializedNamesBeforeInterning)
	{
		using Durin::FName;
		const std::string Limit(FName::MaxSize - 1, 'z');
		const auto Maximum = FName::TryCreateFromPlainName(Limit, INT_MAX);
		ASSERT_TRUE(Maximum);
		EXPECT_EQ(Maximum->ToString(), Limit + "_2147483646");
		const auto Before = Durin::GetNamePoolStats();
		EXPECT_FALSE(FName::TryCreateFromPlainName(std::string(FName::MaxSize, 'q'), 0));
		EXPECT_FALSE(FName::TryCreateFromPlainName("InvalidNumber", uint64{1} << 32));
		EXPECT_FALSE(FName::TryCreateFromPlainName("InvalidNumber", uint64{INT_MAX} + 1));
		EXPECT_FALSE(FName::TryCreateFromPlainName("Invalid\xe2\x82", 0));
		EXPECT_FALSE(FName::TryCreateFromPlainName(std::string_view("A\0B", 3), 0));
		EXPECT_EQ(Durin::GetNamePoolStats().UsedBytes, Before.UsedBytes);
	}

	TEST(FNameTests, PlainNameViewBorrowsDisplayStorageAndExcludesOnlyParsedSuffixes)
	{
		const Durin::FName DefaultName;
		EXPECT_FALSE(DefaultName.HasNumber());
		EXPECT_EQ(DefaultName.GetPlainNameView(), "None");

		const Durin::FName LowerName("viewname_\xe4\xb8\xad");
		const Durin::FName DisplayName("ViewName_\xe4\xb8\xad");
		EXPECT_EQ(LowerName, DisplayName);
		EXPECT_FALSE(DisplayName.HasNumber());
		EXPECT_EQ(DisplayName.GetPlainNameView(), "ViewName_\xe4\xb8\xad");
		EXPECT_EQ(DisplayName.GetPlainNameView().data(), DisplayName.GetDisplayNameEntry()->MakeView().data());

		const Durin::FName ParsedName("ViewActor_0");
		const Durin::FName ExplicitName("ViewActor", 3);
		EXPECT_TRUE(ParsedName.HasNumber());
		EXPECT_TRUE(ExplicitName.HasNumber());
		EXPECT_EQ(ParsedName.GetPlainNameView(), "ViewActor");
		EXPECT_EQ(ExplicitName.GetPlainNameView(), "ViewActor");
		EXPECT_EQ(ParsedName.GetPlainNameView().data(), ExplicitName.GetPlainNameView().data());

		const Durin::FName UnparsedName("ViewActor_04");
		EXPECT_FALSE(UnparsedName.HasNumber());
		EXPECT_EQ(UnparsedName.GetPlainNameView(), "ViewActor_04");
	}

	TEST(FNameTests, WritesCompleteNamesWithoutPartialOutput)
	{
		const std::pair<Durin::FName, std::string> Cases[] = {
			{Durin::FName(), "None"},
			{Durin::FName("Actor"), "Actor"},
			{Durin::FName("Actor_0"), "Actor_0"},
			{Durin::FName("Actor_123"), "Actor_123"},
			{Durin::FName("Actor_04"), "Actor_04"},
			{Durin::FName("\xe4\xb8\xad", 42), "\xe4\xb8\xad_42"},
			{Durin::FName(std::string(Durin::FName::MaxSize - 1, 'x'), INT_MAX - 1),
				std::string(Durin::FName::MaxSize - 1, 'x') + "_2147483646"},
		};
		for (const auto& [Name, Expected] : Cases)
		{
			SCOPED_TRACE(Expected);
			size_t Length = 0;
			EXPECT_FALSE(Name.TryWriteString({}, Length));
			EXPECT_EQ(Length, Expected.size());
			std::vector<char> Buffer(Expected.size() + 2, '!');
			EXPECT_FALSE(Name.TryWriteString(std::span<char>(Buffer.data(), Expected.size()), Length));
			EXPECT_EQ(Buffer, std::vector<char>(Buffer.size(), '!'));
			ASSERT_TRUE(Name.TryWriteString(std::span<char>(Buffer.data(), Expected.size() + 1), Length));
			EXPECT_EQ(std::string_view(Buffer.data(), Length), Expected);
			EXPECT_EQ(Buffer[Length], '\0');
			EXPECT_EQ(Buffer[Length + 1], '!');
			char MaxBuffer[Durin::FName::StringBufferSize];
			ASSERT_TRUE(Name.TryWriteString(MaxBuffer, Length));
			std::string Appended = "Selected: ";
			Name.AppendString(Appended);
			EXPECT_EQ(Appended, "Selected: " + Expected);
			EXPECT_EQ(Name.ToString(), Expected);
			EXPECT_EQ(std::format("Selected: {}", Name), "Selected: " + Expected);
			EXPECT_EQ(std::format("{:*>16.7}", Name), std::format("{:*>16.7}", Expected));
		}
	}

	TEST(FNameTests, FormatsNamesWithStringSpecificationsAndOutputIterators)
	{
		for (const Durin::FName Name : {Durin::FName("Actor"), Durin::FName("Actor_123")})
		{
			const std::string Text = Name.ToString();
			EXPECT_EQ(std::format("{:>{}}", Name, 16), std::format("{:>{}}", Text, 16));
			EXPECT_EQ(std::format("{:^16}", Name), std::format("{:^16}", Text));
			EXPECT_EQ(std::format("{:.{}}", Name, 3), std::format("{:.{}}", Text, 3));
			std::string Output = "Prefix ";
			std::format_to(std::back_inserter(Output), "{}!", Name);
			EXPECT_EQ(Output, "Prefix " + Text + "!");
			char Truncated[3];
			const auto Result = std::format_to_n(Truncated, 3, "{}", Name);
			EXPECT_EQ(Result.size, Text.size());
			EXPECT_EQ(std::string_view(Truncated, 3), Text.substr(0, 3));
			EXPECT_THROW((void)std::vformat("{:d}", std::make_format_args(Name)), std::format_error);
		}
	}

	TEST(FNameTests, PreservesOutOfRangeNumericSuffixesAsPlainNames)
	{
		const Durin::FName LargestSupported("Bone_2147483646");
		const Durin::FName IntMax("Bone_2147483647");
		const Durin::FName TenDigitOverflow("Bone_9999999999");

		EXPECT_EQ(LargestSupported.GetNumber(), 2147483647U);
		EXPECT_EQ(IntMax.GetNumber(), 0U);
		EXPECT_EQ(TenDigitOverflow.GetNumber(), 0U);
		EXPECT_EQ(IntMax.ToString(), "Bone_2147483647");
		EXPECT_EQ(TenDigitOverflow.ToString(), "Bone_9999999999");
		EXPECT_EQ(Durin::FName("Bone_04").ToString(), "Bone_04");
		EXPECT_EQ(Durin::FName("Bone_12345678901").ToString(), "Bone_12345678901");
	}

	TEST(FNameTests, TruncatesLongNamesAtStoredAndUtf8Boundaries)
	{
		const std::string AtLimit(Durin::FName::MaxSize - 1, 'a');
		const std::string OnePastLimit(Durin::FName::MaxSize, 'b');
		const std::string TwoPastLimit(Durin::FName::MaxSize + 1, 'd');
		const std::string FarPastLimit(Durin::FName::MaxSize * 4, 'c');

		EXPECT_EQ(Durin::FName(AtLimit).ToString(), AtLimit);
		EXPECT_EQ(Durin::FName(OnePastLimit).ToString(), OnePastLimit.substr(0, Durin::FName::MaxSize - 1));
		EXPECT_EQ(Durin::FName(TwoPastLimit).ToString(), TwoPastLimit.substr(0, Durin::FName::MaxSize - 1));
		EXPECT_EQ(Durin::FName(FarPastLimit).ToString(), FarPastLimit.substr(0, Durin::FName::MaxSize - 1));
		const std::string Prefix(Durin::FName::MaxSize - 2, 'a');
		const std::string Name = Prefix + "\xe4\xb8\xad";

		EXPECT_EQ(Durin::FName(Name).ToString(), Prefix);
	}

	TEST(FNameTests, CaseComparisonIncludesNumbersAndPreservesUtf8Bytes)
	{
		const Durin::FName UpperName("MIXED_\xe4\xb8\xad\xe6\x96\x87");
		const Durin::FName LowerName("mixed_\xe4\xb8\xad\xe6\x96\x87");
		const Durin::FName UpperAccented("\xc3\x89");
		const Durin::FName LowerAccented("\xc3\xa9");

		EXPECT_TRUE(UpperName.Equals(LowerName));
		EXPECT_FALSE(UpperName.Equals(LowerName, Durin::ENameCase::CaseSensitive));
		EXPECT_FALSE(UpperAccented.Equals(LowerAccented));
		EXPECT_EQ(UpperName.ToString(), "MIXED_\xe4\xb8\xad\xe6\x96\x87");

		const Durin::FName UpperNumberedName("Foo", 3);
		const Durin::FName LowerNumberedName("foo", 3);

		EXPECT_TRUE(UpperNumberedName.Equals(LowerNumberedName));
		EXPECT_FALSE(UpperNumberedName.Equals(LowerNumberedName, Durin::ENameCase::CaseSensitive));
	}

	TEST(FNamePoolShardTests, RehashPreservesCollidingDisplaySpellings)
	{
		// The current display table hashes folded bytes but compares exact spellings.
		const auto Before = Durin::Private::GetNameIndexStats();
		std::vector<std::pair<std::string, Durin::FName>> Names;
		constexpr std::string_view Lower = "collision", Upper = "COLLISION";
		std::string Text = std::string(Lower) + std::to_string(Before.NameCount);
		for (unsigned Variant = 0; Variant < (1u << Lower.size()); ++Variant)
		{
			for (unsigned Bit = 0; Bit < Lower.size(); ++Bit)
				Text[Bit] = (Variant & (1u << Bit)) ? Upper[Bit] : Lower[Bit];
			Names.emplace_back(Text, Durin::FName(Text));
		}
		ASSERT_GT(Durin::Private::GetNameIndexStats().AllocatedBytes, Before.AllocatedBytes);
		for (const auto& [Spelling, Name] : Names)
		{
			EXPECT_EQ(Name, Names.front().second);
			EXPECT_EQ(Name.ToString(), Spelling);
			EXPECT_EQ(Durin::FName(Spelling).GetDisplayNameEntry(), Name.GetDisplayNameEntry());
		}
	}
}

TEST(FPackageIdTests, HashesTheCompleteFoldedUtf8Name)
{
	using namespace Durin;
	EXPECT_FALSE(FPackageId{}.IsValid());
	EXPECT_EQ(FPackageId::FromName(FName{}), FPackageId{});
	// Independent xxhsum -H3 vectors over lowercase bytes without a terminator.
	EXPECT_EQ(FPackageId::FromName(FName("/Game/Brick_12")).Value(), 0x9df7fdb9f5c2f910ull);
	EXPECT_EQ(FPackageId::FromName(FName("/GAME/BRICK", 12)).Value(), 0x9df7fdb9f5c2f910ull);
	EXPECT_EQ(FPackageId::FromName(FName("/Game/Brick_012")).Value(), 0x7ffe2b90bebf91f5ull);
	EXPECT_EQ(FPackageId::FromName(FName("/Game/\xe4\xb8\xadTile")).Value(), 0x022344b638b68649ull);
}
