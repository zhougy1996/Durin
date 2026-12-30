#include "Misc/StringHelper.h"
#include "Misc/StringConvert.h"

#include <gtest/gtest.h>

namespace
{
	TEST(FStringHelperTests, CaseInsensitiveFilteringHandlesMatchesAndEmptyInputs)
	{
		EXPECT_TRUE(Durin::StringUtils::ContainsInsensitive("Transform Location", "location"));
		EXPECT_TRUE(Durin::StringUtils::ContainsInsensitive("StaticMeshComponent", "MESH"));
		EXPECT_TRUE(Durin::StringUtils::ContainsInsensitive("Actor", ""));
		EXPECT_TRUE(Durin::StringUtils::ContainsInsensitive("", ""));
		EXPECT_FALSE(Durin::StringUtils::ContainsInsensitive("Actor", "Component"));
		EXPECT_FALSE(Durin::StringUtils::ContainsInsensitive("", "Actor"));
	}

	TEST(FStringHelperTests, FoldsOnlyAsciiUppercaseCharacters)
	{
		EXPECT_EQ(Durin::StringUtils::ToLowerAscii('A'), 'a');
		EXPECT_EQ(Durin::StringUtils::ToLowerAscii('z'), 'z');
		EXPECT_EQ(Durin::StringUtils::FoldAscii("FBX-Mesh_01"), "fbx-mesh_01");
		EXPECT_EQ(Durin::StringUtils::FoldAscii("\xc3\x84"), "\xc3\x84");
	}

	TEST(FStringHelperTests, FormatsByteSizesWithIecUnits)
	{
		EXPECT_EQ(Durin::StringUtils::FormatByteSize(0), "0 B");
		EXPECT_EQ(Durin::StringUtils::FormatByteSize(1023), "1023 B");
		EXPECT_EQ(Durin::StringUtils::FormatByteSize(1024), "1.00 KiB");
		EXPECT_EQ(Durin::StringUtils::FormatByteSize(1536), "1.50 KiB");
		EXPECT_EQ(Durin::StringUtils::FormatByteSize(1024ull * 1024ull), "1.00 MiB");
		EXPECT_EQ(Durin::StringUtils::FormatByteSize(1024ull * 1024ull * 1024ull), "1.00 GiB");
	}

	TEST(FStringHelperTests, HumanizesCamelCaseAndPreservesAcronyms)
	{
		EXPECT_EQ(Durin::StringUtils::HumanizeName("GroundHeight"), "Ground Height");
		EXPECT_EQ(Durin::StringUtils::HumanizeName("URLValue"), "URL Value");
		EXPECT_EQ(Durin::StringUtils::HumanizeName("HDR"), "HDR");
		EXPECT_EQ(Durin::StringUtils::HumanizeName("border"), "border");
	}

	TEST(FStringHelperTests, ValidatesUtf8ScalarsAndKeepsNulPolicySeparate)
	{
		using namespace Durin::StringUtils;
		EXPECT_TRUE(IsValidUtf8({}));
		EXPECT_TRUE(IsValidUtf8("\xc2\x80\xe0\xa0\x80\xf4\x8f\xbf\xbf"));
		const std::string_view EmbeddedNull("a\0b", 3);
		EXPECT_TRUE(IsValidUtf8(EmbeddedNull));
		EXPECT_FALSE(IsValidUtf8WithoutNulls(EmbeddedNull));
		for (const auto* Invalid : {"\x80", "\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80",
			"\xf0\x80\x80\x80", "\xf4\x90\x80\x80", "\xf0\x90\x80", "\xc2x"})
			EXPECT_FALSE(IsValidUtf8(Invalid));
	}

	TEST(FStringHelperTests, ConvertsUnicodeBetweenWideAndUtf8)
	{
		constexpr std::string_view Utf8 = "Durin-\xe4\xb8\xad\xe6\x96\x87-\xf0\x9f\x8d\x8e";
		const std::wstring Wide = Durin::StringUtils::Utf8ToWide(Utf8);
		EXPECT_FALSE(Wide.empty());
		EXPECT_EQ(Durin::StringUtils::WideToUtf8(Wide), Utf8);
	}
}
