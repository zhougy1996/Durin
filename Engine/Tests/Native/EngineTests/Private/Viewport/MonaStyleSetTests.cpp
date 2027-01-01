#include "gtest/gtest.h"

#include "Rendering/MonaDrawElements.h"
#include "Styling/MonaStyleRegistry.h"

namespace Durin
{
	namespace
	{
		struct FBadgeStyle
		{
			int32 Size = 12;
			std::shared_ptr<const FMonaImageData> Image;
			static auto StyleTypeName() -> FName { return "Test.Badge"; }
			auto IsValid() const -> bool { return Size > 0; }
			auto GetResources() const { return std::array{Image}; }
		};

		struct FOtherStyle
		{
			static auto StyleTypeName() -> FName { return "Test.Other"; }
			auto IsValid() const -> bool { return true; }
		};

		struct FConflictingStyle : FOtherStyle
		{
			static auto StyleTypeName() -> FName { return FBadgeStyle::StyleTypeName(); }
		};
	}

	TEST(FMonaStyleSetTests, InheritsByNameAndRejectsIncompatibleOverrides)
	{
		EXPECT_FALSE(FMonaStyleSetBuilder(FName{}).Build());
		FMonaStyleSetBuilder Core("Test.Core");
		EXPECT_FALSE(Core.Add({}, FBadgeStyle{}));
		ASSERT_TRUE(Core.Add("Small", FBadgeStyle{8}));
		ASSERT_TRUE(Core.Add("Large", FBadgeStyle{24}));
		EXPECT_FALSE(Core.Add("small", FBadgeStyle{9}));
		const auto Parent = Core.Build();
		ASSERT_TRUE(Parent);
		EXPECT_FALSE(Core.Add("Late", FBadgeStyle{}));
		FMonaStyleSetBuilder Child("Test.Child", Parent);
		EXPECT_FALSE(Child.Add("Large", FOtherStyle{}));
		EXPECT_FALSE(Child.Add("Large", FConflictingStyle{}));
		ASSERT_TRUE(Child.Add("Large", FBadgeStyle{32}));
		const auto Theme = Child.Build();
		ASSERT_TRUE(Theme);
		EXPECT_FALSE(FMonaStyleSetBuilder("test.core", Theme).Build());
		EXPECT_EQ(Theme->GetWidgetStyle<FBadgeStyle>("SMALL").Size, 8);
		EXPECT_EQ(Theme->GetWidgetStyle<FBadgeStyle>("Large").Size, 32);
		EXPECT_EQ(Parent->GetWidgetStyle<FBadgeStyle>("Large").Size, 24);
		EXPECT_EQ(Theme->FindWidgetStyle<FOtherStyle>("Small"), nullptr);
		EXPECT_EQ(Theme->FindWidgetStyle<FConflictingStyle>("Large"), nullptr);
		EXPECT_EQ(Theme->FindWidgetStyle<FBadgeStyle>("Missing"), nullptr);
		EXPECT_EQ(Theme->GetWidgetStyle<FBadgeStyle>("Missing").Size, 12);
	}

	TEST(FMonaStyleSetTests, EnumeratesOnlyEffectiveArtworkAndRecordsInvalidEntries)
	{
		const auto PixelsA = std::array<uint8, 4>{1, 2, 3, 255};
		const auto A = FMonaImageData::Create(1, 1, PixelsA);
		const auto PixelsB = std::array<uint8, 4>{4, 5, 6, 255};
		const auto B = FMonaImageData::Create(1, 1, PixelsB);
		FMonaStyleSetBuilder Base("Test.Base");
		ASSERT_TRUE(Base.Add("First", FBadgeStyle{8, A}));
		ASSERT_TRUE(Base.Add("Second", FBadgeStyle{16, B}));
		FMonaStyleSetBuilder Child("Test.Art", Base.Build());
		ASSERT_TRUE(Child.Add("First", FBadgeStyle{8, B}));
		ASSERT_TRUE(Child.Add("Invalid", FBadgeStyle{-1, A}));
		const auto Theme = Child.Build();
		ASSERT_TRUE(Theme);
		EXPECT_EQ(Theme->GetResources(), FMonaNamedStyleSet::FImages{B});
		EXPECT_TRUE(std::ranges::contains(Theme->GetFallbackKeys(), FName("Invalid")));
		EXPECT_EQ(Theme->GetWidgetStyle<FBadgeStyle>("Invalid").Size, 12);
	}

	TEST(FMonaStyleSetTests, ReplacementAndUnregistrationPreserveExistingReaders)
	{
		FMonaStyleSetBuilder First("Test.Registered");
		ASSERT_TRUE(First.Add("Badge", FBadgeStyle{18}));
		auto Old = First.Build();
		FMonaStyleSetBuilder Second("test.registered");
		ASSERT_TRUE(Second.Add("Badge", FBadgeStyle{22}));
		auto Next = Second.Build();
		ASSERT_TRUE(MonaStyleRegistry::Register(Old));
		const auto Child = FMonaStyleSetBuilder("Test.Derived", MonaStyleRegistry::Find("Test.Registered")).Build();
		EXPECT_FALSE(MonaStyleRegistry::Register(Next));
		EXPECT_FALSE(MonaStyleRegistry::Replace(Old, Child));
		EXPECT_TRUE(MonaStyleRegistry::Replace(Old, Next));
		EXPECT_FALSE(MonaStyleRegistry::Replace(Old, Old));
		EXPECT_FALSE(MonaStyleRegistry::Unregister(Old));
		const auto Reader = MonaStyleRegistry::Find("Test.Registered");
		EXPECT_TRUE(MonaStyleRegistry::Unregister(Next));
		EXPECT_FALSE(MonaStyleRegistry::Find("Test.Registered"));
		Old.reset();
		Next.reset();
		ASSERT_TRUE(Reader);
		EXPECT_EQ(Reader->GetWidgetStyle<FBadgeStyle>("Badge").Size, 22);
		ASSERT_TRUE(Child);
		EXPECT_EQ(Child->GetWidgetStyle<FBadgeStyle>("Badge").Size, 18);
	}
}
