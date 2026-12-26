#include "TargetPlatform.h"
#include <gtest/gtest.h>

using namespace Durin;

TEST(FTargetPlatformTests, StableIdentitiesRejectUnknownValues)
{
	static_assert(uint32(ECookTargetPlatform::Win64) == 1 && uint32(ECookTargetPlatform::MacOS) == 2);
	static_assert(uint32(EAssetPayloadTargetPlatform::Win64) == 1 && uint32(EShaderTargetPlatform::MacOS) == 2);
	static_assert(uint32(ECookTargetProfile::Game) == 1 && uint32(EShaderTargetProfile::EditorValidation) == 2);
	for (const auto Platform : {ECookTargetPlatform::Win64, ECookTargetPlatform::MacOS})
	{
		EXPECT_EQ(ParseTargetPlatform(GetTargetPlatformName(Platform)), Platform);
		const auto Shader = ToShaderTargetPlatform(Platform);
		ASSERT_TRUE(Shader);
		EXPECT_EQ(ToCookTargetPlatform(*Shader), Platform);
	}
	EXPECT_EQ(ParseTargetPlatform("macos"), ECookTargetPlatform::MacOS);
	EXPECT_EQ(ParseTargetProfile("game"), ECookTargetProfile::Game);
	EXPECT_FALSE(ParseTargetPlatform("linux"));
	EXPECT_FALSE(ParseTargetProfile("server"));
	EXPECT_TRUE(GetTargetPlatformName(static_cast<ECookTargetPlatform>(99)).empty());
	EXPECT_FALSE(ToShaderTargetPlatform(static_cast<ECookTargetPlatform>(99)));
	EXPECT_FALSE(ToCookTargetPlatform(static_cast<EShaderTargetPlatform>(99)));
	EXPECT_FALSE(ToShaderTargetProfile(static_cast<ECookTargetProfile>(99)));
}

TEST(FTargetPlatformTests, ResolutionExposesPlatformCapabilities)
{
	const auto Mac = ResolveTargetPlatform(ECookTargetPlatform::MacOS);
	ASSERT_TRUE(Mac);
	EXPECT_EQ(Mac->GetShaderTarget(), MetalShaderTarget);
	EXPECT_FALSE(Mac->SupportsCollisionPayload());
	EXPECT_EQ(Mac->GetPlatform(), ECookTargetPlatform::MacOS);
	EXPECT_EQ(Mac->GetTextureFormat({.Usage = ETargetTextureUsage::Color, .bSRGB = true, .bHasTransparency = true}), EPixelFormat::BC3_UNORM_SRGB);
	const auto Windows = ResolveTargetPlatform(ECookTargetPlatform::Win64);
	ASSERT_TRUE(Windows);
	EXPECT_EQ(Windows->GetShaderTarget(), VulkanShaderTarget);
	EXPECT_TRUE(Windows->SupportsCollisionPayload());
	EXPECT_EQ(Windows->GetTextureFormat({.Usage = ETargetTextureUsage::Normal}), EPixelFormat::BC5_UNORM);
	EXPECT_FALSE(ResolveTargetPlatform(ECookTargetPlatform::Invalid));
}

TEST(FTargetPlatformTests, TypedChannelsRequireCompatibleUsageAndLinearTransfer)
{
	for (auto Platform : {ECookTargetPlatform::Win64, ECookTargetPlatform::MacOS})
	{
		const auto* Target = ResolveTargetPlatform(Platform);
		ASSERT_TRUE(Target);
		using enum Image::ERawImageFormat;
		EXPECT_EQ(Target->GetTextureFormat({ETargetTextureUsage::DataMask, G16}), EPixelFormat::R16_UNORM);
		EXPECT_EQ(Target->GetTextureFormat({ETargetTextureUsage::DataMask, RG8}), EPixelFormat::RG8_UNORM);
		EXPECT_EQ(Target->GetTextureFormat({ETargetTextureUsage::Normal, RG8}), EPixelFormat::BC5_UNORM);
		EXPECT_EQ(Target->GetTextureFormat({ETargetTextureUsage::Normal, R16F}), EPixelFormat::Unknown);
		EXPECT_EQ(Target->GetTextureFormat({ETargetTextureUsage::Color, RGBA16F}), EPixelFormat::RGBA16_FLOAT);
		EXPECT_EQ(Target->GetTextureFormat({ETargetTextureUsage::Color, RGBA16F, true}), EPixelFormat::Unknown);
	}
}
