#include "NativePropertyControlTestSupport.h"
#include "Texture/TextureCube.h"
#include "Texture/Texture2D.h"
#include "DObject/Package.h"
#include "Asset/PackageInspection.h"
#include "Asset/Load.h"
#include "Texture/Texture2DBuildDiagnostics.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "DObject/PropertyChange.h"
#include "NativeAssetBuildTestSupport.h"
#include "../DerivedDataBuildTestSupport.h"
#include "../AssetCacheLogTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "TextureTestSupport.h"
#include "Asset/OfflinePreparation.h"
#include "StaticMesh/StaticMesh.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Texture/Texture2DBuild.h"
#include "Texture/Texture2DCompilationTestSupport.h"
#include "Texture/ITextureCompressorModule.h"
#include "Texture/TextureCubeBuild.h"
#include "Texture/TextureDerivedData.h"
#include "Runtime/Engine/Private/Texture/TextureDerivedDataKey.h"
#include "Diagnostics/TexturePayloadInspection.h"
#include "Texture/VolumeTexture.h"
#include "Texture/VolumeTextureBuild.h"
#include "Texture/TextureMipBuilder.h"
#include "Texture/Texture2DBuildOperations.h"
#include "Texture/TextureCubeBuildOperations.h"
#include "Texture/VolumeTextureBuildOperations.h"
#include "Texture/VolumeTextureMipGenerator.h"
#include "DObject/DefaultDeltaPlan.h"
#include "Asset/EditorBulkDataStorage.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace
{
	// Recipe-focused fixtures decode explicitly; request capture itself stays lazy.
	auto DecodeRequestMips(const Durin::FTexture2DBuildRequest& Request)
		-> std::vector<Durin::Image::FImage>
	{
		const auto Mips = Request.Source.GetMipData();
		EXPECT_TRUE(Mips.IsValid());
		std::vector<Durin::Image::FImage> Images;
		if (!Mips.IsValid()) return Images;
		for (uint32 Index = 0; Index < Request.Source.GetLayers()[0].NumMips; ++Index)
			Images.push_back(Durin::Image::FImage::TryCreate(
				Mips.GetMipImage(0, 0, Index).GetInfo(), Mips.GetMipData(0, 0, Index)).value());
		return Images;
	}
}

TEST(FTextureSourceTests, ResolvesVolumeMipsAndKeepsReadHandlesAlive)
{
	const Durin::FTextureSourceBlock Block{
		.Width = 4, .Height = 2, .Depth = 4, .NumSlices = 1};
	const Durin::FTextureSourceLayer Layer{
		.Format = Durin::ETextureSourceFormat::R8_UNORM, .NumMips = 3};
	Durin::FTextureSource Source;
	const Durin::FByteBuffer Bytes(37, std::byte{3});
	ASSERT_TRUE(Source.InitLayered(Durin::ETextureSourceKind::Volume,
		std::span(&Block, 1), std::span(&Layer, 1),
		Durin::ETextureSourceGammaSpace::Linear, Bytes, 1));
	ASSERT_TRUE(Source.IsValid());
	const Durin::FTextureSource::FMipData Mips = Source.GetMipData();
	ASSERT_TRUE(Mips.IsValid());

	Durin::FTextureSourceMipInfo Mip = Source.GetMipInfo(0, 0, 1);
	ASSERT_TRUE(Mip.IsValid());
	EXPECT_EQ(Mip.ImageInfo.Width, 2u);
	EXPECT_EQ(Mip.ImageInfo.Height, 1u);
	EXPECT_EQ(Mip.ImageInfo.Depth, 2u);
	EXPECT_EQ(Mip.PayloadOffset, 32u);
	EXPECT_EQ(Mip.PayloadSize, 4u);
	EXPECT_FALSE(Source.GetMipInfo(1, 0, 0).IsValid());

	const Durin::Image::FImageView View = Mips.GetMipImage(0, 0, 2);
	ASSERT_TRUE(View.IsValid());
	ASSERT_EQ(View.GetPixels().size(), 1u);
	Source.ReleaseSourceMemory();
	EXPECT_EQ(View.GetPixels()[0], std::byte{3});
}

TEST(FTextureSourceTests, InitApisKeepCanonicalIdentityAcrossLosslessStorage)
{
	Durin::Image::FImage Image;
	const Durin::FByteBuffer Pixels(4 * 4 * 4, std::byte{0x2a});
	auto ImageResult1 = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Durin::Image::ERawImageFormat::RGBA8,
		.GammaSpace = Durin::Image::EImageGammaSpace::SRGB}, Pixels);
	ASSERT_TRUE(ImageResult1);
	Image = std::move(*ImageResult1);
	Durin::FTextureSource Raw;
	Durin::FTextureSource Compressed;
	ASSERT_TRUE(Raw.Init2D(Image.GetView(), 4, 0,
		Durin::ETextureSourceCompression::Raw));
	ASSERT_TRUE(Compressed.Init2D(Image.GetView(), 4, 0,
		Durin::ETextureSourceCompression::RunLength));
	EXPECT_EQ(Compressed.GetCompression(),
		Durin::ETextureSourceCompression::RunLength);
	EXPECT_LT(Compressed.GetBulkData().GetPayloadSize(), Pixels.size());
	EXPECT_EQ(Raw.GetIdentity(), Compressed.GetIdentity());
	const Durin::FTextureSource::FMipData FirstMips = Compressed.GetMipData();
	const Durin::FTextureSource::FMipData SharedMips = Compressed.GetMipData();
	ASSERT_TRUE(FirstMips.IsValid());
	EXPECT_TRUE(FirstMips.GetData().SharesStorageWith(SharedMips.GetData()));
	const Durin::FSharedByteBuffer BaseMip = FirstMips.GetMipData(0, 0, 0);
	EXPECT_EQ(BaseMip.GetSize(), Pixels.size());
	EXPECT_TRUE(BaseMip.SharesStorageWith(FirstMips.GetData()));
	Compressed.ReleaseSourceMemory();
	const Durin::FTextureSource::FMipData ReloadedMips = Compressed.GetMipData();
	ASSERT_TRUE(ReloadedMips.IsValid());
	EXPECT_FALSE(FirstMips.GetData().SharesStorageWith(ReloadedMips.GetData()));
	EXPECT_TRUE(std::ranges::equal(FirstMips.GetData().GetBytes(), Pixels));

	const Durin::FByteBuffer UpdatedPixels(4 * 4 * 4, std::byte{0x33});
	auto ImageResult2 = Durin::Image::FImage::TryCreate(Image.GetInfo(), UpdatedPixels);
	ASSERT_TRUE(ImageResult2);
	auto UpdatedImage = std::move(*ImageResult2);
	ASSERT_TRUE(Compressed.Init2D(UpdatedImage.GetView(), 4));
	const Durin::FTextureSource::FMipData UpdatedMips = Compressed.GetMipData();
	ASSERT_TRUE(UpdatedMips.IsValid());
	EXPECT_FALSE(FirstMips.GetData().SharesStorageWith(UpdatedMips.GetData()));
	EXPECT_TRUE(std::ranges::equal(UpdatedMips.GetData().GetBytes(), UpdatedPixels));
	EXPECT_TRUE(std::ranges::equal(FirstMips.GetData().GetBytes(), Pixels));
}

TEST(FTextureSourceTests, ZstdRecompressionPreservesIdentityBuffersAndRollback)
{
	using namespace Durin;
	for (const auto Format : {ETextureSourceFormat::RGBA8, ETextureSourceFormat::RGBA32_FLOAT})
	{
		const FTextureSourceBlock Block{.Width = 16, .Height = 16, .Depth = 2, .NumSlices = 2};
		const FTextureSourceLayer Layers[] = {{.Format = Format, .NumMips = 2},
			{.Format = ETextureSourceFormat::R8_UNORM, .NumMips = 1}};
		const size_t Stride = Format == ETextureSourceFormat::RGBA8 ? 4 : 16;
		FByteBuffer Pixels((16 * 16 * 4 + 8 * 8 * 2) * Stride + 16 * 16 * 4);
		for (size_t Index = 0; Index < Pixels.size(); ++Index)
			Pixels[Index] = static_cast<std::byte>(Index % 251);
		FTextureSource Source;
		ASSERT_TRUE(Source.InitLayered(ETextureSourceKind::Volume, std::span(&Block, 1),
			Layers, ETextureSourceGammaSpace::Linear, Pixels, 4, 0, ETextureSourceCompression::Raw));
		const auto Identity = Source.GetIdentity();
		const auto Instance = Source.GetBulkData().GetInstanceId();
		const auto Prior = Source.GetMipData().GetData();
		const auto Key = Durin::Testing::BuildTexture2DDerivedDataKey({.SourceIdentity = Identity, .BuilderVersion = 0x123456789abcdef0ull,
			.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game});
		ASSERT_TRUE(Source.Recompress());
		EXPECT_EQ(Source.GetCompression(), ETextureSourceCompression::Zstd);
		EXPECT_EQ(Source.GetIdentity(), Identity);
		EXPECT_EQ(Source.GetBulkData().GetInstanceId(), Instance);
		EXPECT_EQ(Durin::Testing::BuildTexture2DDerivedDataKey({.SourceIdentity = Source.GetIdentity(), .BuilderVersion = 0x123456789abcdef0ull,
			.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game}), Key);
		EXPECT_TRUE(std::ranges::equal(Prior.GetBytes(), Pixels));
		Source.ReleaseSourceMemory();
		const auto Reloaded = Source.GetMipData().GetData();
		EXPECT_TRUE(std::ranges::equal(Reloaded.GetBytes(), Pixels));
		const auto Stored = Source.GetBulkData().GetPayload().GetResult().value();
		ASSERT_TRUE(Source.Recompress());
		EXPECT_TRUE(Source.GetBulkData().GetPayload().GetResult().value().SharesStorageWith(Stored));
		EXPECT_FALSE(Source.Recompress(static_cast<ETextureSourceCompression>(255)));
		EXPECT_TRUE(Source.GetMipData().GetData().SharesStorageWith(Reloaded));
		EXPECT_EQ(Source.GetIdentity(), Identity);
		ASSERT_TRUE(Source.Recompress(ETextureSourceCompression::RunLength));
		ASSERT_TRUE(Source.Recompress(ETextureSourceCompression::Raw));
		EXPECT_TRUE(std::ranges::equal(Source.GetMipData().GetData().GetBytes(), Pixels));
	}
}

TEST(FTextureSourceTests, ZstdFallsBackAndRejectsDamagedFrames)
{
	using namespace Durin;
	Image::FImage Image;
	auto ImageResult3 = Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(4, std::byte{9}));
	ASSERT_TRUE(ImageResult3);
	Image = std::move(*ImageResult3);
	FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image.GetView(), 4));
	EXPECT_EQ(Source.GetCompression(), ETextureSourceCompression::Raw);
	auto ImageResult4 = Image::FImage::TryCreate({.Width = 64, .Height = 64,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(64 * 64 * 4, std::byte{9}));
	ASSERT_TRUE(ImageResult4);
	Image = std::move(*ImageResult4);
	ASSERT_TRUE(Source.Init2D(Image.GetView(), 4));
	ASSERT_EQ(Source.GetCompression(), ETextureSourceCompression::Zstd);
	const auto Read = Source.GetBulkData().GetPayload().GetResult();
	ASSERT_TRUE(Read);
	const FByteBuffer Valid(Read->GetBytes().begin(), Read->GetBytes().end());
	std::vector<FByteBuffer> Damaged;
	for (size_t Size = 1; Size < Valid.size(); ++Size)
		Damaged.emplace_back(Valid.begin(), Valid.begin() + Size);
	Damaged.push_back(Valid); Damaged.back().push_back(std::byte{0});
	Damaged.push_back(Valid); Damaged.back().insert(Damaged.back().end(), Valid.begin(), Valid.end());
	Damaged.push_back(Valid); Damaged.back()[0] ^= std::byte{1};
	Damaged.push_back(Valid); Damaged.back().back() ^= std::byte{1};
	// The single-segment frame uses a two-byte content size. Add a dictionary ID,
	// alter its decoded length, and advertise an excessive non-single window.
	ASSERT_EQ(std::to_integer<uint8>(Valid[4]), 0x60u);
	Damaged.push_back(Valid); Damaged.back()[4] |= std::byte{1};
	Damaged.back().insert(Damaged.back().begin() + 5, std::byte{1});
	Damaged.push_back(Valid); Damaged.back()[5] ^= std::byte{1};
	Damaged.push_back(Valid); Damaged.back()[4] = std::byte{0};
	Damaged.back()[5] = std::byte{0xf8};
	for (const auto& Bytes : Damaged)
	{
		Source.ReleaseSourceMemory();
		ASSERT_TRUE(const_cast<FEditorBulkData&>(Source.GetBulkData()).UpdatePayload(Bytes));
		EXPECT_FALSE(Source.GetMipData().IsValid());
		const auto Before = Source.GetBulkData().GetPayloadId();
		EXPECT_FALSE(Source.Recompress());
		EXPECT_EQ(Source.GetBulkData().GetPayloadId(), Before);
	}
}

TEST(FTextureSourceTests, RejectsUnknownCodecAndCanonicalHashMismatch)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Image::FImage Image;
	auto ImageResult5 = Image::FImage::TryCreate({.Width = 16, .Height = 16,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(1024, std::byte{31}));
	ASSERT_TRUE(ImageResult5);
	Image = std::move(*ImageResult5);
	FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image.GetView(), 4));
	auto* Codec = FTextureSource::StaticStruct()->FindPropertyByName("Compression", Durin::EPropertyScope::DeclaredOnly);
	auto* Hash = FTextureSource::StaticStruct()->FindPropertyByName("CanonicalPayloadHashLow", Durin::EPropertyScope::DeclaredOnly);
	ASSERT_NE(Codec, nullptr); ASSERT_NE(Hash, nullptr);
	*Codec->ContainerPtrToValuePtr<ETextureSourceCompression>(&Source) = static_cast<ETextureSourceCompression>(255);
	EXPECT_FALSE(Source.IsValid()); EXPECT_FALSE(Source.GetMipData().IsValid());
	EXPECT_FALSE(Source.Recompress());
	*Codec->ContainerPtrToValuePtr<ETextureSourceCompression>(&Source) = ETextureSourceCompression::Zstd;
	*Hash->ContainerPtrToValuePtr<uint64>(&Source) ^= 1;
	EXPECT_FALSE(Source.GetMipData().IsValid()); EXPECT_FALSE(Source.Recompress());
}

TEST(FTextureSourceTests, StorageOnlyCommitKeepsCookedPixelsAndOwner)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Texture = NewObject<DTexture2D>();
	Image::FImage Image;
	auto ImageResult6 = Image::FImage::TryCreate({.Width = 16, .Height = 16,
		.Format = Image::ERawImageFormat::RGBA8, .GammaSpace = Image::EImageGammaSpace::SRGB}, FByteBuffer(16 * 16 * 4, std::byte{71}));
	ASSERT_TRUE(ImageResult6);
	Image = std::move(*ImageResult6);
	FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image.GetView(), 4, 0, ETextureSourceCompression::Raw));
	Texture->SetSource(Source);
	const auto Build = [&]() {
		const auto Input = Texture->CreateBuildRequest({}).value();
		FTexturePlatformData Platform;
		auto Built = BuildTexture2D({.SourceMips = DecodeRequestMips(Input), .Settings = {.bSRGB = true}});
		EXPECT_TRUE(Built);
		if (!Built) return FByteBuffer{};
		Platform = std::move(*Built);
		FByteBuffer Bytes;
		FCanonicalMemoryWriter Writer(Bytes, EArchivePurpose::DerivedDataPayload,
			{.Target = {"Win64", "Game"}});
		Platform.Serialize(Writer);
		EXPECT_FALSE(Writer.IsError());
		return Bytes;
	};
	const auto Before = Build();
	ASSERT_TRUE(Source.Recompress());
	ASSERT_TRUE(Texture->ReplaceSourceStorage(Source));
	EXPECT_EQ(Texture->GetSource().GetOwner(), Texture);
	EXPECT_EQ(Build(), Before);
	FTextureSource Different;
	ASSERT_TRUE(Different.Init2D(Image.GetView(), 4));
	EXPECT_FALSE(Texture->ReplaceSourceStorage(Different));
}

TEST(FTextureSourceTests, Texture2DPreservesSuppliedMipChainForBuild)
{
	InitializeDObjectSystem();
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_NE(Texture, nullptr);
	std::vector<Durin::Image::FImage> Images(3);
	std::vector<Durin::Image::FImageView> Views;
	for (uint32 Index = 0; Index < 3; ++Index)
	{
		const uint32 Size = 4u >> Index;
		auto ImageResult7 = Durin::Image::FImage::TryCreate({.Width = Size, .Height = Size,
			.Format = Durin::Image::ERawImageFormat::RGBA8,
			.GammaSpace = Durin::Image::EImageGammaSpace::SRGB}, Durin::FByteBuffer(Size * Size * 4, static_cast<std::byte>(Index * 70)));
		ASSERT_TRUE(ImageResult7);
		Images[Index] = std::move(*ImageResult7);
		Views.push_back(Images[Index].GetView());
	}
	auto PreparedSource = Durin::PrepareTexture2DSourceMipChain(Views, 4, 0);
	ASSERT_TRUE(PreparedSource);
	Texture->SetSource(std::move(*PreparedSource));
	const auto Input = Texture->CreateBuildRequest({}).value();
	ASSERT_EQ(DecodeRequestMips(Input).size(), 3u);
	Durin::FTexturePlatformData Platform;
	auto BuildResult = Durin::BuildTexture2D({.SourceMips = DecodeRequestMips(Input),
		.Settings = {.bSRGB = true}});
	ASSERT_TRUE(BuildResult);
	Platform = std::move(*BuildResult);
	EXPECT_EQ(Platform.Mips.size(), 3u);
	EXPECT_EQ(Platform.Mips.back().Width, 1u);
}

TEST(FTextureSourceTests, ImageBuildRetainsAlphaPresentOnlyInSuppliedLowerMip)
{
	std::vector<Durin::Image::FImage> Mips(2);
	auto ImageResult8 = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(16, std::byte{255}));
	ASSERT_TRUE(ImageResult8);
	Mips[0] = std::move(*ImageResult8);
	auto ImageResult9 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4, std::byte{0}));
	ASSERT_TRUE(ImageResult9);
	Mips[1] = std::move(*ImageResult9);
	Durin::FTexturePlatformData Platform;
	auto Result = Durin::BuildTexture2D({.SourceMips = Mips, .Settings = {.bSRGB = true}});
	ASSERT_TRUE(Result);
	Platform = std::move(*Result);
	EXPECT_EQ(Platform.PixelFormat, Durin::EPixelFormat::BC3_UNORM_SRGB);
	ASSERT_EQ(Platform.Mips.size(), 2u);
}

TEST(FTextureSourceTests, SourcePreparationFailurePreservesInstalledState)
{
	InitializeDObjectSystem();
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_NE(Texture, nullptr);
	Durin::Image::FImage ImportedImage;
	auto ImageResult10 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4, std::byte{1}));
	EXPECT_TRUE(ImageResult10);
	if (ImageResult10) ImportedImage = std::move(*ImageResult10);
	Durin::FTextureSource Imported;
	EXPECT_TRUE(Imported.Init2D(ImportedImage.GetView(), 4));
	Texture->SetSource(Imported);
	const Durin::FXxHash128 Identity = Texture->GetSource().GetIdentity();
	auto ImageResult11 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(3, std::byte{2}));
	EXPECT_FALSE(ImageResult11);
	EXPECT_FALSE(Durin::PrepareTexture2DSourceMipChain({}, 4, 0));
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
}

TEST(FTextureSourceTests, ResolvesBlockLayerMipOrderingAndRejectsOversizedLayouts)
{
	const std::vector<Durin::FTextureSourceBlock> Blocks = {
		{.Width = 2, .Height = 1},
		{.Width = 1, .Height = 1, .NumSlices = 2}};
	const std::vector<Durin::FTextureSourceLayer> Layers = {
		{.Format = Durin::ETextureSourceFormat::R8_UNORM, .NumMips = 2},
		{.Format = Durin::ETextureSourceFormat::RG8_UNORM, .NumMips = 1}};
	Durin::FTextureSource Source;
	const Durin::FByteBuffer Bytes(15, std::byte{4});
	ASSERT_TRUE(Source.InitLayered(Durin::ETextureSourceKind::TextureArray,
		Blocks, Layers, Durin::ETextureSourceGammaSpace::Linear, Bytes, 2));
	Durin::FTextureSourceMipInfo Mip = Source.GetMipInfo(1, 0, 1);
	ASSERT_TRUE(Mip.IsValid());
	EXPECT_EQ(Mip.PayloadOffset, 9u);
	EXPECT_EQ(Mip.PayloadSize, 2u);
	EXPECT_EQ(Mip.ImageInfo.SliceCount, 2u);
	Mip = Source.GetMipInfo(1, 1, 0);
	ASSERT_TRUE(Mip.IsValid());
	EXPECT_EQ(Mip.PayloadOffset, 11u);
	EXPECT_EQ(Mip.PayloadSize, 4u);

	const Durin::FTextureSourceBlock Oversized{
		.Width = std::numeric_limits<uint32>::max(),
		.Height = std::numeric_limits<uint32>::max()};
	const Durin::FTextureSourceLayer OversizedLayer{
		.Format = Durin::ETextureSourceFormat::RGBA32_FLOAT};
	Durin::FTextureSource OversizedSource;
	EXPECT_FALSE(OversizedSource.InitLayered(Durin::ETextureSourceKind::Texture2D,
		std::span(&Oversized, 1), std::span(&OversizedLayer, 1),
		Durin::ETextureSourceGammaSpace::Linear, {}));
}

TEST(FTextureSourceTests, TextureOwnsSourceAndBuildInputCapturesIdentity)
{
	InitializeDObjectSystem();
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_NE(Texture, nullptr);
	EXPECT_EQ(Texture->GetSource().GetOwner(), Texture);
	const auto EmptyCapture = Texture->CreateBuildRequest({});
	ASSERT_FALSE(EmptyCapture);
	EXPECT_EQ(EmptyCapture.error().Code, Durin::ETexture2DInputError::EmptyMips);
	Durin::Image::FImage ImportedImage;
	auto ImageResult12 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4, std::byte{8}));
	EXPECT_TRUE(ImageResult12);
	if (ImageResult12) ImportedImage = std::move(*ImageResult12);
	Durin::FTextureSource Imported;
	EXPECT_TRUE(Imported.Init2D(ImportedImage.GetView(), 4));
	Texture->SetSource(Imported);
	EXPECT_EQ(Texture->GetSource().GetOwner(), Texture);
	const auto BuildInput = Texture->CreateBuildRequest({}).value();
	EXPECT_EQ(BuildInput.Source.GetOwner(), nullptr);
	ASSERT_FALSE(DecodeRequestMips(BuildInput).empty());
	EXPECT_EQ(BuildInput.Source.GetIdentity(),
		Texture->GetSource().GetIdentity());
	Texture->SetBuildSettings(Durin::ETextureUsage::Color, true, 0,
		Durin::ETextureCompressionQuality::High,
		Durin::ETextureAlphaMipMode::Average, 0.5f);
}

TEST(FTextureSourceTests, ImageBuildInputSurvivesSourceReplacementWithoutPixelCopies)
{
	InitializeDObjectSystem();
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	auto ImageResult13 = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(16, std::byte{17}));
	ASSERT_TRUE(ImageResult13);
	auto PixelsImage = std::move(*ImageResult13);
	Durin::FTextureSource Pixels;
	ASSERT_TRUE(Pixels.Init2D(PixelsImage.GetView(), 4));
	Texture->SetSource(Pixels);
	const auto Input = Texture->CreateBuildRequest({.MaxResolution = 1}).value();
	ASSERT_EQ(DecodeRequestMips(Input).size(), 1u);
	const auto SourceBuffer = Texture->GetSource().GetMipData().GetData();
	EXPECT_TRUE(DecodeRequestMips(Input).front().GetView().GetBuffer().SharesStorageWith(SourceBuffer));
	auto ImageResult14 = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(16, std::byte{29}));
	ASSERT_TRUE(ImageResult14);
	PixelsImage = std::move(*ImageResult14);
	ASSERT_TRUE(Pixels.Init2D(PixelsImage.GetView(), 4));
	Texture->SetSource(Pixels);
	EXPECT_NE(Input.Source.GetIdentity(), Texture->GetSource().GetIdentity());
	EXPECT_EQ(DecodeRequestMips(Input).front().GetPixels().front(), std::byte{17});
	EXPECT_EQ(Input.Settings.MaxResolution, 1u);
}

TEST(FTextureSourceTests, RebuildPreservesAuthoredStorageAndRejectsMismatchedReplacement)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "ImagePayloadRebuildDdc");
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/ImagePayloadRebuild", Path));
	Durin::DTexture2D* Texture = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Texture));
	Durin::Image::FImage Image;
	auto ImageResult15 = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Durin::Image::ERawImageFormat::RGBA8,
		.GammaSpace = Durin::Image::EImageGammaSpace::SRGB}, Durin::FByteBuffer(64, std::byte{255}));
	ASSERT_TRUE(ImageResult15);
	Image = std::move(*ImageResult15);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image.GetView(), 4, 0, Durin::ETextureSourceCompression::RunLength));
	Texture->SetSource(Source);
	const auto Identity = Texture->GetSource().GetIdentity();
	const auto Buffer = Texture->GetSource().GetMipData().GetData();
	ASSERT_TRUE(Texture->CachePlatformData(Texture->CreateBuildRequest({}).value(),
		{}));
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_EQ(Texture->GetSource().GetCompression(), Durin::ETextureSourceCompression::RunLength);
	EXPECT_EQ(Texture->GetSource().GetGammaSpace(), Durin::ETextureSourceGammaSpace::SRGB);
	EXPECT_TRUE(Texture->GetSource().GetMipData().GetData().SharesStorageWith(Buffer));
	const auto* Platform = Texture->GetPlatformData();
	auto ImageResult16 = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(64, std::byte{41}));
	ASSERT_TRUE(ImageResult16);
	auto DifferentImage = std::move(*ImageResult16);
	Durin::FTextureSource Different;
	ASSERT_TRUE(Different.Init2D(DifferentImage.GetView(), 4));
	const auto Rejected = Texture->CachePlatformData(Texture->CreateBuildRequest({}).value(),
		{.SourceReplacement = Different});
	EXPECT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error().Code, Durin::ETextureBuildOperationFailure::Failed);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_EQ(Texture->GetPlatformData(), Platform);
	ASSERT_TRUE(Texture->CachePlatformData(Durin::MakeTexture2DBuildRequest(Different).value(),
		{.SourceReplacement = Different}));
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Different.GetIdentity());
}

TEST(FTexture2DTests, CompilationAdmissionRetainsInputCauseWithoutPublishing)
{
	InitializeDObjectSystem();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_NE(Texture, nullptr);
	const auto ObjectPath = Texture->GetObjectPath();
	uint32 Completions = 0;
	const auto Empty = Texture->BeginCachePlatformData({},
		[&](Durin::FTextureOperationResult) { ++Completions; });
	EXPECT_FALSE(Empty);
	EXPECT_EQ(Empty.error().Code, Durin::ETextureBuildOperationFailure::InvalidInput);
	EXPECT_FALSE(Empty.error().InputReason.empty());
	EXPECT_FALSE(!Texture->IsAsyncCacheComplete());
	EXPECT_EQ(Completions, 0u);
	EXPECT_FALSE(Texture->HasPlatformData());

	Durin::Image::FImage Image;
	auto ImageResult17 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(ImageResult17);
	Image = std::move(*ImageResult17);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image.GetView(), 4));
	auto Request = Durin::MakeTexture2DBuildRequest(Source).value();
	Texture->SetSource(Source);
	Request.Source = Texture->GetSource();
	const auto Missing = Texture->BeginCachePlatformData({.Build = std::move(Request)});
	EXPECT_FALSE(Missing);
	EXPECT_EQ(Missing.error().Code, Durin::ETextureBuildOperationFailure::InvalidInput);
	EXPECT_FALSE(!Texture->IsAsyncCacheComplete());

	const auto Invalid = Texture->CachePlatformData(Durin::MakeTexture2DBuildRequest(Source, {.Usage = static_cast<Durin::ETextureUsage>(255)}).value());
	EXPECT_FALSE(Invalid);
	EXPECT_EQ(Invalid.error().Code, Durin::ETextureBuildOperationFailure::InvalidInput);
	EXPECT_EQ(Invalid.error().InputReason, "Texture2D build settings are invalid.");
	EXPECT_FALSE(Texture->HasPlatformData());
}

TEST(FTexturePlatformDataTests, EnsureDoesNotBuildMissingAuthoredData)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	auto ExpectMissingAuthoredData = []<typename TTexture>() {
		auto* Texture = Durin::NewObject<TTexture>();
		Durin::DTexture& Base = *Texture;
		const auto RevisionIdentity = Texture->GetPlatformDataShared();
		EXPECT_EQ(Texture->GetPlatformData(), nullptr);
		EXPECT_FALSE(Base.HasPlatformData());
		EXPECT_EQ(Base.GetAssetImportData(), nullptr);
		EXPECT_EQ(std::as_const(Base).GetAssetImportData(), nullptr);
		EXPECT_FALSE(Base.FinishCachePlatformData());
		EXPECT_EQ(Texture->GetPlatformData(), nullptr);
	};
	ExpectMissingAuthoredData.template operator()<Durin::DTexture2D>();
	ExpectMissingAuthoredData.template operator()<Durin::DTextureCube>();
	ExpectMissingAuthoredData.template operator()<Durin::DVolumeTexture>();
}

TEST(FTexturePlatformDataTests, SynchronousCacheUsesCurrentSourceWithoutAnAsyncRequest)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "SynchronousTextureSourceCache");
	auto Image = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(64, std::byte{0x80}));
	ASSERT_TRUE(Image);
	auto Check = []<typename TTexture>(Durin::FTextureSource Source) {
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(std::is_same_v<TTexture, Durin::DTexture2D>
			? "/TextureImportTests/SyncSource2D" : std::is_same_v<TTexture, Durin::DVolumeTexture>
				? "/TextureImportTests/SyncSourceVolume" : Source.GetKind() == Durin::ETextureSourceKind::LongLatCube
					? "/TextureImportTests/SyncSourceHDRCube" : "/TextureImportTests/SyncSourceCube", Path));
		TTexture* Texture = nullptr;
		ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Texture));
		if constexpr (std::is_same_v<TTexture, Durin::DTextureCube>)
		{
			const bool bHDR = Source.GetKind() == Durin::ETextureSourceKind::LongLatCube;
			Texture->SetBuildSettings(bHDR ? Durin::ETextureCubeSourceLayout::EquirectangularPanorama
				: Durin::ETextureCubeSourceLayout::SixFaces, 4, 0.0f, Source.GetWidth(), Source.GetHeight(), !bHDR,
				bHDR ? Durin::ETextureCubeOutput::HDR : Durin::ETextureCubeOutput::LDR);
		}
		if constexpr (std::is_same_v<TTexture, Durin::DVolumeTexture>)
			Texture->SetBuildSettings({.OutputFormat = Durin::EVolumeTextureFormat::RGBA8_UNORM});
		Source.ReleaseSourceMemory();
		const auto Probe = Durin::Testing::AttachBuildSourceReadProbe(Source, Source.GetBulkData(), "Payload");
		ASSERT_TRUE(Probe);
		Texture->SetSource(std::move(Source));
		Texture->GetPackage()->ClearDirty();
		const auto Identity = Texture->GetSource().GetIdentity();
		const auto SourceInstance = Texture->GetSource().GetBulkData().GetInstanceId();
		EXPECT_FALSE(Texture->FinishCachePlatformData());
		EXPECT_FALSE(Texture->HasPlatformData());
		Texture->CachePlatformData(false);
		ASSERT_TRUE(Texture->HasPlatformData());
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
		EXPECT_FALSE(Texture->GetPackage()->IsDirty());
		const auto Installed = Texture->GetPlatformDataShared();
		Texture->BeginCachePlatformData();
		EXPECT_EQ(Texture->GetPlatformDataShared(), Installed);
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		// A warm synchronous cache must resolve descriptors before source bytes,
		// retaining the authored storage instance and package state for every family.
		const auto Reads = Probe->GetReadStats().RequestCount;
		Texture->GetSource().ReleaseSourceMemory();
		Texture->SetPlatformData(nullptr);
		Texture->CachePlatformData(false);
		ASSERT_TRUE(Texture->HasPlatformData());
		EXPECT_EQ(Probe->GetReadStats().RequestCount, Reads);
		EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
		EXPECT_EQ(Texture->GetSource().GetBulkData().GetInstanceId(), SourceInstance);
		EXPECT_FALSE(Texture->GetPackage()->IsDirty());
		Durin::MarkObjectHierarchyAsGarbage(Texture->GetPackage());
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	};
	Durin::FTextureSource Source2D;
	ASSERT_TRUE(Source2D.Init2D(Image->GetView(), 4));
	Check.template operator()<Durin::DTexture2D>(std::move(Source2D));
	std::array<Durin::Image::FImageView, 6> Faces;
	Faces.fill(Image->GetView());
	Durin::FTextureSource SourceCube;
	ASSERT_TRUE(SourceCube.InitCube(Faces, 4));
	Check.template operator()<Durin::DTextureCube>(std::move(SourceCube));
	auto HDRImage = Durin::Image::FImage::TryCreate({.Width = 8, .Height = 4,
		.Format = Durin::Image::ERawImageFormat::RGBA32F}, Durin::FByteBuffer(8 * 4 * 16));
	ASSERT_TRUE(HDRImage);
	Durin::FTextureSource SourceHDR;
	ASSERT_TRUE(SourceHDR.InitLongLatCube(HDRImage->GetView(), 4));
	Check.template operator()<Durin::DTextureCube>(std::move(SourceHDR));
	auto VolumeImage = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 4, .Depth = 2,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(128, std::byte{0x80}));
	ASSERT_TRUE(VolumeImage);
	Durin::FTextureSource SourceVolume;
	ASSERT_TRUE(SourceVolume.InitVolume(VolumeImage->GetView()));
	Check.template operator()<Durin::DVolumeTexture>(std::move(SourceVolume));
}

namespace
{
	template<typename TTexture>
	auto CheckAsyncTextureCache(Durin::FTextureSource Source, const char* PackageName) -> void
	{
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(PackageName, Path));
		TTexture* Texture = nullptr;
		ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Texture));
		if constexpr (std::is_same_v<TTexture, Durin::DTextureCube>)
			Texture->SetBuildSettings(Durin::ETextureCubeSourceLayout::SixFaces, 4, 0.0f, 4, 4, true);
		Source.ReleaseSourceMemory();
		const auto Probe = Durin::Testing::AttachBuildSourceReadProbe(Source, Source.GetBulkData(), "Payload");
		ASSERT_TRUE(Probe);
		Texture->SetSource(std::move(Source));
		Texture->GetPackage()->ClearDirty();
		const auto SourceIdentity = Texture->GetSource().GetIdentity();
		const auto SourceInstance = Texture->GetSource().GetBulkData().GetInstanceId();
		std::atomic_bool bEntered = false, bRelease = false;
		std::atomic_bool bFailDispatch = false;
		std::atomic_uint32_t Computed = 0;
		uint32 Notifications = 0;
		struct FCompileScope
		{
			std::atomic_bool& Release;
			Durin::FDelegateHandle Handle;
			~FCompileScope()
			{
				Release.store(true);
				Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
				Durin::FAssetCompilingManager::Get().FinishAllCompilation();
				Durin::FAssetCompilingManager::Get().OnAssetPostCompile().Remove(Handle);
			}
		} Scope{bRelease, Durin::FAssetCompilingManager::Get().OnAssetPostCompile().AddLambda(
			[&](const Durin::FAssetPostCompileData& Data) {
				for (const auto& Asset : Data.Assets) if (Asset.Get() == Texture)
				{
					++Notifications;
					EXPECT_TRUE(Texture->IsAsyncCacheComplete());
					EXPECT_TRUE(Texture->HasPlatformData());
				}
			})};
		Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests(
			[&](uint64, Durin::ETexture2DCompilationPhase Phase) {
				if (Phase == Durin::ETexture2DCompilationPhase::Building)
				{
					if (bFailDispatch.exchange(false)) throw std::runtime_error("Shared texture cache dispatch failure");
					bEntered.store(true);
					while (!bRelease.load()) std::this_thread::yield();
				}
				if (Phase == Durin::ETexture2DCompilationPhase::AwaitingApply) ++Computed;
			});
		const auto WaitUntil = [](auto Predicate) {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!Predicate() && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
			return Predicate();
		};
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(WaitUntil([&] { return bEntered.load(); }));
		EXPECT_EQ(Probe->GetReadStats().RequestCount, 0u);
		EXPECT_FALSE(Texture->IsAsyncCacheComplete());
		EXPECT_FALSE(Texture->HasPendingRenderResourceInitialization());
		EXPECT_EQ(Texture->GetResource(), nullptr);
		Texture->BeginCachePlatformData(); // Reuses the active request.
		Texture->PostLoad(); // Repeated PostLoad also preserves the active request.
		EXPECT_EQ(Durin::FAssetCompilingManager::Get().GetNumRemainingAssets(), 1u);
		const auto PendingInspection = Durin::InspectTexturePayloads(*Texture);
		for (const auto& Entry : PendingInspection.Entries)
			if (Entry.Stage == Durin::ETexturePayloadStage::DerivedData || Entry.Stage == Durin::ETexturePayloadStage::Decoded)
				EXPECT_EQ(Entry.Repair, Durin::ETexturePayloadRepairAction::None);
		EXPECT_EQ(Probe->GetReadStats().RequestCount, 0u);
		EXPECT_FALSE(Texture->FinishCachePlatformData(1e-6));
		EXPECT_FALSE(Texture->IsAsyncCacheComplete());
		bRelease.store(true);
		ASSERT_TRUE(WaitUntil([&] { return Computed.load() >= 1; }));
		EXPECT_FALSE(Texture->HasPlatformData()); // A worker never installs into the object.
		EXPECT_FALSE(Texture->FinishCachePlatformData(0.0));
		EXPECT_EQ(Notifications, 0u);
		Texture->BlockOnAnyAsyncBuild();
		ASSERT_TRUE(Texture->IsAsyncCacheComplete());
		ASSERT_TRUE(Texture->HasPlatformData());
		EXPECT_EQ(Notifications, 1u);
		const auto Installed = Texture->GetPlatformDataShared();
		Texture->PostLoad();
		ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
		EXPECT_EQ(Texture->GetPlatformDataShared(), Installed);
		EXPECT_EQ(Notifications, 1u);
		EXPECT_EQ(Texture->GetSource().GetIdentity(), SourceIdentity);
		EXPECT_EQ(Texture->GetSource().GetBulkData().GetInstanceId(), SourceInstance);
		EXPECT_FALSE(Texture->GetPackage()->IsDirty());

		const auto Reads = Probe->GetReadStats().RequestCount;
		Texture->GetSource().ReleaseSourceMemory();
		Texture->SetPlatformData(nullptr);
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(WaitUntil([&] { return Computed.load() >= 2; }));
		EXPECT_EQ(Probe->GetReadStats().RequestCount, Reads); // Warm DDC reads no source bytes.
		Durin::FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
		Texture->BlockOnAnyAsyncBuild();
		EXPECT_FALSE(Texture->FinishCachePlatformData(10.0));
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		EXPECT_FALSE(Texture->HasPlatformData());
		EXPECT_EQ(Notifications, 1u);
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(WaitUntil([&] {
			Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
			return Texture->IsAsyncCacheComplete();
		}));
		EXPECT_TRUE(Texture->HasPlatformData());
		EXPECT_EQ(Notifications, 2u); // Tick and explicit wait share one application.

		Texture->SetPlatformData(nullptr);
		const auto BeforeInstall = Computed.load();
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(WaitUntil([&] { return Computed.load() > BeforeInstall; }));
		using FPlatformData = std::remove_cvref_t<decltype(*Texture->GetPlatformData())>;
		Texture->SetPlatformData(std::make_unique<FPlatformData>(*Installed));
		const auto Replacement = Texture->GetPlatformDataShared();
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
		Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
		EXPECT_EQ(Texture->GetPlatformDataShared(), Replacement);
		EXPECT_EQ(Notifications, 3u); // The old result completed before the external install.

		Texture->SetPlatformData(nullptr);
		const auto BeforeMutation = Computed.load();
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(WaitUntil([&] { return Computed.load() > BeforeMutation; }));
		Texture->SetSource(Texture->GetSource().CopyTornOff());
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		EXPECT_FALSE(Texture->HasPlatformData());
		Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
		EXPECT_FALSE(Texture->HasPlatformData());
		EXPECT_EQ(Notifications, 4u);
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
		EXPECT_EQ(Notifications, 5u);
		uint32 ExpectedNotifications = 5;
		Texture->SetPlatformData(nullptr);
		bFailDispatch.store(true);
		Texture->BeginCachePlatformData();
		Texture->BlockOnAnyAsyncBuild();
		if constexpr (std::is_same_v<TTexture, Durin::DTexture2D>)
		{
			const auto Failed = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
			EXPECT_EQ(Failed.Phase, Durin::ETexture2DCompilationPhase::Failed);
			Texture->BlockOnAnyAsyncBuild();
			const auto Unchanged = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
			EXPECT_EQ(Unchanged.RequestId, Failed.RequestId);
			EXPECT_EQ(Unchanged.Phase, Failed.Phase);
			EXPECT_EQ(Unchanged.Diagnostic, Failed.Diagnostic);
		}
		EXPECT_FALSE(Texture->FinishCachePlatformData(10.0));
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		EXPECT_FALSE(Texture->HasPlatformData());
		Texture->CachePlatformData(false);
		ASSERT_TRUE(Texture->HasPlatformData());
		EXPECT_TRUE(Texture->FinishCachePlatformData(10.0));
		EXPECT_EQ(Notifications, ExpectedNotifications);
		if constexpr (std::is_same_v<TTexture, Durin::DVolumeTexture>)
		{
			Texture->SetBuildSettings({.OutputFormat = Durin::EVolumeTextureFormat::RGBA8_UNORM});
			Texture->BeginCachePlatformData(); // The G8 source cannot build RGBA8 output.
			EXPECT_FALSE(Texture->FinishCachePlatformData(10.0));
			EXPECT_TRUE(Texture->IsAsyncCacheComplete());
			EXPECT_FALSE(Texture->HasPlatformData());
			EXPECT_EQ(Texture->GetSource().GetIdentity(), SourceIdentity);
			EXPECT_EQ(Notifications, ExpectedNotifications);
			Texture->SetBuildSettings({});
			Texture->BeginCachePlatformData();
			ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
			EXPECT_EQ(Notifications, ++ExpectedNotifications);
		}

		Texture->SetPlatformData(nullptr);
		bEntered.store(false);
		bRelease.store(false);
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(WaitUntil([&] { return bEntered.load(); }));
		Durin::FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
		bRelease.store(true);
		EXPECT_FALSE(Texture->FinishCachePlatformData(10.0));
		EXPECT_FALSE(Texture->HasPlatformData());
		EXPECT_EQ(Notifications, ExpectedNotifications);
		Texture->BeginCachePlatformData();
		ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
		EXPECT_EQ(Notifications, ++ExpectedNotifications);

		Texture->SetPlatformData(nullptr);
		Texture->BeginCachePlatformData();
		Texture->BeginDestroy();
		Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		EXPECT_FALSE(Texture->HasPlatformData());
		EXPECT_TRUE(Texture->IsPendingKill());
		EXPECT_EQ(Notifications, ExpectedNotifications);
		if constexpr (std::is_same_v<TTexture, Durin::DTexture2D>)
		{
			const auto Request = Durin::MakeTexture2DBuildRequest(Texture->GetSource()).value();
			const auto Built = Texture->CachePlatformData(Request);
			ASSERT_FALSE(Built);
			EXPECT_EQ(Built.error().Code, Durin::ETextureBuildOperationFailure::Unavailable);
			bool bCalled = false;
			EXPECT_FALSE(Texture->BeginCachePlatformData({.Build = Request},
				[&](Durin::FTextureOperationResult) { bCalled = true; }));
			EXPECT_FALSE(bCalled);
		}
		else if constexpr (std::is_same_v<TTexture, Durin::DTextureCube>)
		{
			const auto Built = Texture->CachePlatformData(Durin::FTextureCubeBuildRequest{});
			ASSERT_FALSE(Built);
			EXPECT_EQ(Built.error().Code, Durin::ETextureBuildOperationFailure::Unavailable);
		}
		else
		{
			const auto Built = Texture->CachePlatformData({.Source = Texture->GetSource().CopyTornOff(),
				.Settings = Texture->GetBuildSettings()});
			ASSERT_FALSE(Built);
			EXPECT_EQ(Built.error().Code, Durin::ETextureBuildOperationFailure::Unavailable);
		}
		Texture->PostLoad();
		Texture->BeginCachePlatformData();
		EXPECT_FALSE(Texture->HasPlatformData());
		EXPECT_EQ(Durin::FAssetCompilingManager::Get().GetNumRemainingAssets(), 0u);
		auto* Closed = Durin::NewObject<TTexture>(Texture->GetPackage(), "ClosedCompletionProbe");
		ASSERT_NE(Closed, nullptr);
		Closed->SetPlatformData(std::make_unique<FPlatformData>(*Installed));
		Closed->BeginDestroy();
		EXPECT_TRUE(Closed->HasPlatformData());
		EXPECT_FALSE(Closed->FinishCachePlatformData(0.0));
		EXPECT_FALSE(Closed->FinishCachePlatformData(10.0));
		Durin::MarkObjectHierarchyAsGarbage(Texture->GetPackage());
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FTexturePlatformDataTests, AsyncCacheSharesCompletionCancellationAndMutationSemantics)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "SharedAsyncTextureCache");
	auto Image = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(64, std::byte{0x80}));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source2D;
	ASSERT_TRUE(Source2D.Init2D(Image->GetView(), 4));
	CheckAsyncTextureCache<Durin::DTexture2D>(std::move(Source2D), "/TextureImportTests/SharedAsync2D");
	std::array<Durin::Image::FImageView, 6> Faces;
	Faces.fill(Image->GetView());
	Durin::FTextureSource SourceCube;
	ASSERT_TRUE(SourceCube.InitCube(Faces, 4));
	CheckAsyncTextureCache<Durin::DTextureCube>(std::move(SourceCube), "/TextureImportTests/SharedAsyncCube");
	auto Volume = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 4, .Depth = 2,
		.Format = Durin::Image::ERawImageFormat::G8}, Durin::FByteBuffer(32, std::byte{0x80}));
	ASSERT_TRUE(Volume);
	Durin::FTextureSource SourceVolume;
	ASSERT_TRUE(SourceVolume.InitVolume(Volume->GetView()));
	CheckAsyncTextureCache<Durin::DVolumeTexture>(std::move(SourceVolume), "/TextureImportTests/SharedAsyncVolume");
}

TEST(FTexturePlatformDataTests, TeardownDuringRetirementRejectsReplacement)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	struct FDrainRequests
	{
		~FDrainRequests() { Durin::FAssetCompilingManager::Get().FinishAllCompilation(); }
	} Drain;
	auto Image = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
	const auto Request = Durin::MakeTexture2DBuildRequest(Source).value();
	for (uint32 Replacement = 0; Replacement < 3; ++Replacement)
	{
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(Replacement == 0
			? "/TextureImportTests/ClosedAsyncReplacement" : Replacement == 1
			? "/TextureImportTests/ClosedSyncReplacement" : "/TextureImportTests/ClosedExternalReplacement", Path));
		Durin::DTexture2D* Texture = nullptr;
		ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Texture));
		Texture->SetSource(Source.CopyTornOff());
		ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = Request},
			[Texture](Durin::FTextureOperationResult Result) {
				EXPECT_EQ(Result.Status, Durin::ETextureCompilationStatus::Succeeded);
				Texture->BeginDestroy();
			}));
		if (Replacement == 0) EXPECT_FALSE(Texture->BeginCachePlatformData({.Build = Request}));
		else if (Replacement == 1)
		{
			const auto Built = Texture->CachePlatformData(Request);
			ASSERT_FALSE(Built);
			EXPECT_EQ(Built.error().Code, Durin::ETextureBuildOperationFailure::Unavailable);
		}
		else Texture->SetPlatformData(nullptr);
		EXPECT_TRUE(Texture->IsPendingKill());
		EXPECT_TRUE(Texture->HasPlatformData());
		EXPECT_FALSE(Texture->FinishCachePlatformData());
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		EXPECT_EQ(Durin::FAssetCompilingManager::Get().GetNumRemainingAssets(), 0u);
		Durin::MarkObjectHierarchyAsGarbage(Texture->GetPackage());
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FTexturePlatformDataTests, ObjectDestroyFlagsStillRouteCancellation)
{
	InitializeDObjectSystem();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	auto Image = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	std::optional<Durin::FTextureOperationResult> Terminal;
	ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = Durin::MakeTexture2DBuildRequest(Source).value()},
		[&](Durin::FTextureOperationResult Result) { Terminal = std::move(Result); }));
	// The object lifecycle marks BeginDestroyed before invoking the override.
	Texture->SetInternalFlags(Durin::EObjectInternalFlags::BeginDestroyed);
	Texture->BeginDestroy();
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Terminal);
	EXPECT_EQ(Terminal->Status, Durin::ETextureCompilationStatus::Canceled);
	EXPECT_FALSE(Texture->HasPlatformData());
	Durin::MarkObjectHierarchyAsGarbage(Texture);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

namespace
{
	void CheckTextureCompilerShutdown()
	{
		using namespace Durin;
		InitializeDObjectSystem();
		ASSERT_TRUE(EnsureTextureCompilingManager());
		auto Pixels = Image::FImage::TryCreate({.Width = 1, .Height = 1,
			.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(4));
		ASSERT_TRUE(Pixels);
		FTextureSource Source;
		ASSERT_TRUE(Source.Init2D(Pixels->GetView(), 4));
		auto* Texture = NewObject<DTexture2D>();
		uint32 Completions = 0;
		ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = MakeTexture2DBuildRequest(Source).value()},
			[&](FTextureOperationResult) { ++Completions; }));
		ASSERT_EQ(Completions, 0u);
		ShutdownAssetCompilingManager();
		EXPECT_EQ(Completions, 1u);
		EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	}
}

TEST(FTextureCompilationDeathTest, ShutdownDeliversAcceptedRequestBeforeReturning)
{
	GTEST_FLAG_SET(death_test_style, "threadsafe");
	EXPECT_EXIT({ CheckTextureCompilerShutdown(); std::_Exit(testing::Test::HasFailure() ? 1 : 0); },
		testing::ExitedWithCode(0), "");
}

TEST(FTexture2DBuildModuleTests, KeepsProductsValueOwned)
{
	Durin::FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	const auto Module = Durin::ITextureCompressorModule::Get();
	ASSERT_TRUE(Module);
	EXPECT_TRUE(Module->GetBuildVersion(Durin::ETextureBuildKind::Texture2D) != 0);
	Durin::FTexture2DBuildRequest Request;
	Durin::Image::FImage SourceDataImage;
	auto ImageResult18 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	EXPECT_TRUE(ImageResult18);
	if (ImageResult18) SourceDataImage = std::move(*ImageResult18);
	Durin::FTextureSource SourceData;
	EXPECT_TRUE(SourceData.Init2D(SourceDataImage.GetView(), 4));
	Request = Durin::MakeTexture2DBuildRequest(SourceData).value();
	const Durin::FXxHash128 SourceIdentity =
		Request.Source.GetIdentity();
	const auto BuildResult =
		Durin::BuildTexture2DPlatformData(Request);
	ASSERT_TRUE(BuildResult) << Durin::FormatTexture2DBuildError(BuildResult.error());
	EXPECT_EQ(DecodeRequestMips(Request).front().GetPixels().size(), 4u);
	EXPECT_EQ(Request.Source.GetIdentity(), SourceIdentity);
	EXPECT_TRUE(BuildResult->IsValid());
}

TEST(FTexture2DBuildModuleTests, ReturnsDiagnosticsAndCancelsInsideMipGeneration)
{
	using namespace Durin;
	const auto Invalid = BuildTexture2D({});
	ASSERT_FALSE(Invalid);
	EXPECT_FALSE(Invalid.error().empty());
	auto Source = Image::FImage::TryCreate({.Width = 8, .Height = 8,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(8 * 8 * 4));
	ASSERT_TRUE(Source);
	std::vector<Image::FImage> Mips{std::move(*Source)};
	uint32 Checks = 0;
	const auto Canceled = BuildTexture2D({.SourceMips = Mips,
		.ShouldCancel = [&] { return ++Checks >= 3; }});
	ASSERT_FALSE(Canceled);
	EXPECT_GE(Checks, 3u);
	EXPECT_NE(Canceled.error().find("cancel"), std::string::npos);
}

TEST(FTexture2DTests, TerminalRequestsRetireObjectRecordsAndBoundDiagnostics)
{
	InitializeDObjectSystem();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	constexpr uint32 PlatformData = 300;
	uint32 CompletionCount = 0;
	std::vector<Durin::DTexture2D*> Textures;
	Textures.reserve(PlatformData);
	for (uint32 Index = 0; Index < PlatformData; ++Index)
	{
		auto* Texture = Durin::NewObject<Durin::DTexture2D>(
			Durin::GetTransientPackage(), Durin::FName(std::format("TextureCompileLifetime{}", Index)));
		ASSERT_NE(Texture, nullptr);
		Textures.push_back(Texture);
		Durin::Image::FImage SourceImage;
		auto ImageResult20 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
			.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
		EXPECT_TRUE(ImageResult20);
		if (ImageResult20) SourceImage = std::move(*ImageResult20);
		Durin::FTextureSource Source;
		EXPECT_TRUE(Source.Init2D(SourceImage.GetView(), 4));
		ASSERT_TRUE(Texture->BeginCachePlatformData({
			.Build = Durin::MakeTexture2DBuildRequest(Source, {.Usage = static_cast<Durin::ETextureUsage>(255)}).value(),
			.Priority = Durin::ETexture2DCompilationPriority::Background},
			[&](Durin::FTextureOperationResult Result) {
				++CompletionCount;
				EXPECT_EQ(Result.Status, Durin::ETextureCompilationStatus::Failed);
			}));
	}
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(CompletionCount, PlatformData);
	EXPECT_EQ(Durin::FAssetCompilingManager::Get().GetNumRemainingAssets(), 0u);
	EXPECT_LE(std::ranges::count_if(Textures, [](const auto* Texture) {
		return Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId != 0;
	}), 256);
}

TEST(FTexture2DTests, BuildStatusReportsApplicationFailureAndClearsOnRetry)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/BuildStatusRetry", Path));
	auto* Texture = Durin::NewObject<Durin::DTexture2D>(
		Durin::CreatePackage(Path), Durin::FName("BuildStatusRetry"));
	ASSERT_NE(Texture, nullptr);
	auto Image = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
	const auto Submit = [&] {
		auto Build = Durin::MakeTexture2DBuildRequest(Source).value();
		Build.bPersistDerivedData = false;
		return Texture->BeginCachePlatformData({.Build = std::move(Build)});
	};
	ASSERT_TRUE(Submit());
	EXPECT_FALSE(Texture->IsAsyncCacheComplete());
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	const auto Failed = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
	EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_EQ(Failed.Phase, Durin::ETexture2DCompilationPhase::Failed);
	EXPECT_EQ(Failed.Diagnostic, "Texture build failed.");

	Texture->SetSource(Source.CopyTornOff());
	ASSERT_TRUE(Submit());
	const auto Retrying = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
	EXPECT_FALSE(Texture->IsAsyncCacheComplete());
	EXPECT_TRUE(Retrying.Diagnostic.empty());
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	const auto Ready = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
	EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_EQ(Ready.Phase, Durin::ETexture2DCompilationPhase::Ready);
	EXPECT_TRUE(Ready.Diagnostic.empty());
}

TEST(FTexture2DTests, DispatchFailureDeliversTerminalResultOnceAndAllowsRetry)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/DispatchFailureMailbox", Path));
	auto* Texture = Durin::NewObject<Durin::DTexture2D>(Durin::CreatePackage(Path), "DispatchFailureMailbox");
	ASSERT_NE(Texture, nullptr);
	auto Image = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
	Texture->SetSource(Source.CopyTornOff());
	uint32 CompletionCount = 0;
	std::optional<Durin::FTextureOperationResult> Terminal;
	struct FDrainRequests
	{
		~FDrainRequests()
		{
			Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		}
	} DrainRequests;
	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests(
		[](uint64, Durin::ETexture2DCompilationPhase Phase) {
			if (Phase == Durin::ETexture2DCompilationPhase::Building)
				throw std::runtime_error("Dispatch failure before posting a texture result");
		});
	const auto Submit = [&] {
		auto Build = Durin::MakeTexture2DBuildRequest(Source).value();
		Build.bPersistDerivedData = false;
		return Texture->BeginCachePlatformData({.Build = std::move(Build)},
			[&](Durin::FTextureOperationResult Result) { ++CompletionCount; Terminal = std::move(Result); });
	};
	ASSERT_TRUE(Submit());
	EXPECT_FALSE(Texture->FinishCachePlatformData(10.0));
	ASSERT_TRUE(Terminal);
	EXPECT_EQ(Terminal->Status, Durin::ETextureCompilationStatus::Failed);

	EXPECT_EQ(Terminal->Diagnostic, "Texture build failed.");
	EXPECT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).Diagnostic, "Dispatch failure before posting a texture result");
	EXPECT_EQ(Texture->GetPlatformData(), nullptr);
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(CompletionCount, 1u);
	EXPECT_EQ(Durin::FAssetCompilingManager::Get().GetNumRemainingAssets(), 0u);
	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
	ASSERT_TRUE(Submit());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	ASSERT_TRUE(Terminal);
	EXPECT_TRUE(Terminal->Succeeded());
	EXPECT_EQ(CompletionCount, 2u);
}

TEST(FTexture2DTests, CancellationAfterWorkCompletionDiscardsProductAndNotifiesOnce)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/CanceledCompletedWork", Path));
	auto* Texture = Durin::NewObject<Durin::DTexture2D>(
		Durin::CreatePackage(Path), Durin::FName("CanceledCompletedWork"));
	ASSERT_NE(Texture, nullptr);
	auto Image = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
	Texture->SetSource(Source.CopyTornOff());
	std::atomic<bool> bWorkCompleted = false;
	uint32 CompletionCount = 0;
	std::optional<Durin::FTextureOperationResult> Terminal;
	struct FDrainRequests
	{
		~FDrainRequests()
		{
			Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		}
	} DrainRequests;
	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests(
		[&](uint64, Durin::ETexture2DCompilationPhase Phase) {
			if (Phase == Durin::ETexture2DCompilationPhase::AwaitingApply) bWorkCompleted.store(true);
		});
	auto Build = Durin::MakeTexture2DBuildRequest(Source).value();
	Build.bPersistDerivedData = false;
	ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = std::move(Build)},
		[&](Durin::FTextureOperationResult Result) {
			++CompletionCount;
			Terminal = std::move(Result);
			EXPECT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).Phase,
				Durin::ETexture2DCompilationPhase::Canceled);
			EXPECT_TRUE(Texture->IsAsyncCacheComplete());
		}));
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!bWorkCompleted.load() && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
	ASSERT_TRUE(bWorkCompleted.load());
	EXPECT_EQ(CompletionCount, 0u);
	Durin::DObject* Objects[] = {Texture};
	Durin::FAssetCompilingManager::Get().MarkCompilationAsCanceled(Objects);
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Terminal);
	EXPECT_EQ(Terminal->Status, Durin::ETextureCompilationStatus::Canceled);
	EXPECT_EQ(Texture->GetPlatformData(), nullptr);
	EXPECT_EQ(CompletionCount, 1u);
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(CompletionCount, 1u);
}

TEST(FTexture2DTests, BlockOnAnyAsyncBuildAppliesSelectedResultWithoutCancelingOrPumpingCallbacks)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	ASSERT_TRUE(Durin::InitializeGameThreadTaskExecutor());
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/BlockingCompilation", Path));
	auto* Texture = Durin::NewObject<Durin::DTexture2D>(Durin::CreatePackage(Path), "BlockingCompilation");
	auto Image = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image->GetView(), 4));
	Texture->SetSource(Source.CopyTornOff());
	Texture->GetPackage()->ClearDirty();
	Texture->BlockOnAnyAsyncBuild(); // An idle wait does not start a build.
	EXPECT_FALSE(Texture->HasPlatformData());
	std::atomic_bool bComputed = false;
	uint32 Completions = 0;
	std::optional<Durin::FTextureOperationResult> Terminal;
	struct FDrainRequests
	{
		~FDrainRequests()
		{
			Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		}
	} DrainRequests;
	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests([&](uint64, Durin::ETexture2DCompilationPhase Phase) {
		if (Phase == Durin::ETexture2DCompilationPhase::AwaitingApply) bComputed.store(true);
	});
	for (uint32 Entry = 0; Entry < 3; ++Entry)
	{
		Texture->SetPlatformData(nullptr);
		bComputed.store(false);
		Completions = 0;
		Terminal.reset();
		auto Request = Durin::MakeTexture2DBuildRequest(Source).value();
		Request.bPersistDerivedData = false;
		ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = std::move(Request), .ResultApplication = {.bMarkPackageDirty = false}},
			[&](Durin::FTextureOperationResult Result) {
				++Completions;
				Terminal = std::move(Result);
				EXPECT_TRUE(Texture->IsAsyncCacheComplete());
				EXPECT_TRUE(Texture->HasPlatformData());
				Texture->BlockOnAnyAsyncBuild(); // The completed callback can observe the same wait boundary.
			}));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (!bComputed.load() && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
		ASSERT_TRUE(bComputed.load());
		EXPECT_EQ(Completions, 0u);
		EXPECT_FALSE(Texture->HasPlatformData());
		const auto RequestId = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId;
		Durin::Tasks::FTaskEvent Gate("TextureBlockingWaitIsolation");
		auto CallbackRan = std::make_shared<std::atomic_bool>(false);
		auto Unrelated = Durin::Tasks::Launch("TextureBlockingWaitIsolation", [CallbackRan] { *CallbackRan = true; }, Gate, Durin::Tasks::ETaskPriority::Default, Durin::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		Gate.Trigger();
		if (Entry == 0) Texture->BlockOnAnyAsyncBuild();
		else if (Entry == 1) (void)Texture->Modify(false);
		else
		{
			Durin::FPropertyEditProposal Proposal;
			ASSERT_TRUE(Texture->PreEditChangeProperty(Proposal));
		}
		ASSERT_TRUE(Terminal);
		EXPECT_EQ(Terminal->Status, Durin::ETextureCompilationStatus::Succeeded);
		EXPECT_EQ(Completions, 1u);
		const auto Diagnostic = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
		EXPECT_EQ(Diagnostic.Phase, Durin::ETexture2DCompilationPhase::Ready);
		EXPECT_EQ(Diagnostic.RequestId, RequestId);
		EXPECT_TRUE(Texture->HasPlatformData());
		EXPECT_EQ(Texture->GetSource().GetIdentity(), Source.GetIdentity());
		EXPECT_FALSE(Texture->GetPackage()->IsDirty());
		EXPECT_FALSE(*CallbackRan);
		Texture->BlockOnAnyAsyncBuild();
		EXPECT_EQ(Completions, 1u);
		EXPECT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId, RequestId);
		EXPECT_FALSE(*CallbackRan);
		Durin::ProcessThreadUntilIdle();
		EXPECT_TRUE(*CallbackRan);
	}
}

TEST(FTexture2DTests, SourceAndSettingsMutationRetireWorkBeforeChangingInputs)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/MutationBarrier", Path));
	auto* Texture = Durin::NewObject<Durin::DTexture2D>(Durin::CreatePackage(Path), "MutationBarrier");
	ASSERT_NE(Texture, nullptr);
	auto Image = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Original, Replacement;
	ASSERT_TRUE(Original.Init2D(Image->GetView(), 4));
	auto OtherImage = Durin::Image::FImage::TryCreate(Image->GetInfo(), Durin::FByteBuffer(4, std::byte{255}));
	ASSERT_TRUE(OtherImage);
	ASSERT_TRUE(Replacement.Init2D(OtherImage->GetView(), 4));
	Texture->SetSource(Original.CopyTornOff());
	std::atomic<bool> bWorkCompleted = false;
	uint32 CompletionCount = 0;
	struct FDrainRequests
	{
		~FDrainRequests()
		{
			Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		}
	} DrainRequests;
	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests(
		[&](uint64, Durin::ETexture2DCompilationPhase Phase) {
			if (Phase == Durin::ETexture2DCompilationPhase::AwaitingApply) bWorkCompleted.store(true);
		});
	for (uint32 Mutation = 0; Mutation < 2; ++Mutation)
	{
		bWorkCompleted.store(false);
		const auto Before = Texture->GetSource().GetIdentity();
		const auto Usage = Texture->GetUsage();
		auto Build = Durin::MakeTexture2DBuildRequest(Texture->GetSource()).value();
		Build.bPersistDerivedData = false;
		ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = std::move(Build)},
			[&, Before, Usage](Durin::FTextureOperationResult Result) {
				++CompletionCount;
				EXPECT_EQ(Result.Status, Mutation == 0 ? Durin::ETextureCompilationStatus::Succeeded : Durin::ETextureCompilationStatus::Canceled);
				EXPECT_TRUE(Result.Diagnostic.empty());
				EXPECT_EQ(Texture->GetSource().GetIdentity(), Before);
				EXPECT_EQ(Texture->GetUsage(), Usage);
				const auto Reentrant = Texture->BeginCachePlatformData({.Build = Durin::MakeTexture2DBuildRequest(Texture->GetSource()).value()});
				EXPECT_TRUE(Reentrant); // The common wait drains this follow-up before the mutation proceeds.
			}));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (!bWorkCompleted.load() && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
		ASSERT_TRUE(bWorkCompleted.load());
		if (Mutation == 0) Texture->SetSource(Replacement.CopyTornOff());
		else
		{
			// A mutation must retire and identify an already-canceled predecessor too.
			Durin::FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
			Texture->SetBuildSettings(Durin::ETextureUsage::Normal, false, 0,
				Durin::ETextureCompressionQuality::Normal, Durin::ETextureAlphaMipMode::Average, 0.5f);
		}
		EXPECT_EQ(CompletionCount, Mutation + 1);
		EXPECT_FALSE(!Texture->IsAsyncCacheComplete());
		EXPECT_EQ(Texture->GetPlatformData(), nullptr);
	}
}

TEST(FTexture2DTests, PlatformCacheIsDeferredIdempotentAndFinishesOnlySelectedTexture)
{
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	struct FDrainRequests
	{
		~FDrainRequests() { Durin::FAssetCompilingManager::Get().FinishAllCompilation(); }
	} DrainRequests;
	auto MakeTexture = [](const char* Name, uint32 Width) {
		Durin::FPackagePath Path;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(std::format("/TextureImportTests/{}", Name), Path));
		auto* Texture = Durin::NewObject<Durin::DTexture2D>(
			Durin::CreatePackage(Path), Durin::FName(Name));
		Durin::Image::FImage Image;
		auto ImageResult21 = Durin::Image::FImage::TryCreate({.Width = Width, .Height = 1,
			.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(Width * 4));
		EXPECT_TRUE(ImageResult21);
		if (ImageResult21) Image = std::move(*ImageResult21);
		Durin::FTextureSource Source;
		EXPECT_TRUE(Source.Init2D(Image.GetView(), 4));
		Texture->SetSource(std::move(Source));
		Texture->BeginCachePlatformData();
		return Texture;
	};
	auto* First = MakeTexture("DeferredCacheFirst", 2);
	auto* Second = MakeTexture("DeferredCacheSecond", 4);
	EXPECT_FALSE(First->IsAsyncCacheComplete());
	EXPECT_FALSE(First->HasPlatformData());
	const auto RequestId = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*First).RequestId;
	First->BeginCachePlatformData();
	EXPECT_EQ(RequestId, Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*First).RequestId);
	const auto ReadyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while ((Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*First).Phase
			!= Durin::ETexture2DCompilationPhase::AwaitingApply
		|| Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Second).Phase
			!= Durin::ETexture2DCompilationPhase::AwaitingApply)
		&& std::chrono::steady_clock::now() < ReadyDeadline) std::this_thread::yield();
	ASSERT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*First).Phase,
		Durin::ETexture2DCompilationPhase::AwaitingApply);
	ASSERT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Second).Phase,
		Durin::ETexture2DCompilationPhase::AwaitingApply);
	Durin::FAssetCompileProcessParams Expired;
	Expired.Deadline = std::chrono::steady_clock::now();
	Durin::FAssetCompilingManager::Get().ProcessAsyncTasks(Expired);
	EXPECT_FALSE(First->HasPlatformData());
	ASSERT_TRUE(First->FinishCachePlatformData());
	EXPECT_TRUE(First->IsAsyncCacheComplete());
	EXPECT_FALSE(Second->IsAsyncCacheComplete());
	EXPECT_FALSE(Second->HasPlatformData());
	ASSERT_TRUE(Second->FinishCachePlatformData());
	EXPECT_EQ(First->GetPlatformData()->Mips.front().Width, 2u);
	EXPECT_EQ(Second->GetPlatformData()->Mips.front().Width, 4u);
	const auto* Installed = First->GetPlatformData();
	First->BeginCachePlatformData();
	EXPECT_EQ(Installed, First->GetPlatformData());

	First->SetSource(Second->GetSource().CopyTornOff());
	First->BeginCachePlatformData();
	// Invalidating a pending request must allow a replacement immediately.
	First->SetSource(Second->GetSource().CopyTornOff());
	First->BeginCachePlatformData();
	ASSERT_TRUE(First->FinishCachePlatformData());
	EXPECT_EQ(First->GetPlatformData()->Mips.front().Width, 4u);
}

TEST(FTexture2DTests, PendingLimitIncludesFinishedComputesUntilDeliveryReturns)
{
	InitializeDObjectSystem();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	constexpr uint32 PendingLimit = 1024;
	uint32 CompletionCount = 0;
	auto MakeRequest = [] {
		Durin::Image::FImage SourceImage;
		auto ImageResult22 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
			.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(4));
		EXPECT_TRUE(ImageResult22);
		if (ImageResult22) SourceImage = std::move(*ImageResult22);
		Durin::FTextureSource Source;
		EXPECT_TRUE(Source.Init2D(SourceImage.GetView(), 4));
		return Durin::FTexture2DCompilationRequest{
			.Build = Durin::MakeTexture2DBuildRequest(Source, {.Usage = static_cast<Durin::ETextureUsage>(255)}).value()};
	};
	auto* Overflow = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_NE(nullptr, Overflow);
	Durin::DTexture2D* FirstSubmitted = nullptr;
	struct FDrainRequests
	{
		~FDrainRequests() { Durin::FAssetCompilingManager::Get().FinishAllCompilation(); }
	} DrainRequests;
	for (uint32 Index = 0; Index < PendingLimit; ++Index)
	{
		auto* Texture = Durin::NewObject<Durin::DTexture2D>(
			Durin::GetTransientPackage(), Durin::FName(std::format("PendingLimitTexture{}", Index)));
		ASSERT_NE(nullptr, Texture);
		if (Index == 0) FirstSubmitted = Texture;
		ASSERT_TRUE(Texture->BeginCachePlatformData(MakeRequest(),
			[&, Texture](Durin::FTextureOperationResult Result) {
				EXPECT_EQ(Durin::ETextureCompilationStatus::Failed, Result.Status);
				const auto Status = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
				EXPECT_EQ(Status.Phase, Durin::ETexture2DCompilationPhase::Failed);
				EXPECT_TRUE(Texture->IsAsyncCacheComplete());
				if (++CompletionCount == 1)
				{
					const auto Rejected = Overflow->BeginCachePlatformData(MakeRequest(), {});
					EXPECT_FALSE(Rejected);
					EXPECT_EQ(Rejected.error().Code, Durin::ETextureBuildOperationFailure::Busy);
					// A throwing consumer must release its request slot and allow the rest to drain.
					throw std::runtime_error("Completion failure for lifetime regression");
				}
			}));
	}
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*FirstSubmitted).Phase
			!= Durin::ETexture2DCompilationPhase::AwaitingApply
		&& std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
	EXPECT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*FirstSubmitted).Phase,
		Durin::ETexture2DCompilationPhase::AwaitingApply);
	EXPECT_FALSE(FirstSubmitted->IsAsyncCacheComplete());
	EXPECT_EQ(0u, CompletionCount);
	const auto Rejected = Overflow->BeginCachePlatformData(MakeRequest(), {});
	EXPECT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error().Code, Durin::ETextureBuildOperationFailure::Busy);
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(PendingLimit, CompletionCount);
	EXPECT_EQ(0u, Durin::FAssetCompilingManager::Get().GetNumRemainingAssets());
	ASSERT_TRUE(Overflow->BeginCachePlatformData(MakeRequest(),
		[&](Durin::FTextureOperationResult) { ++CompletionCount; }));
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(PendingLimit + 1, CompletionCount);
}

TEST(FTexture2DTests, SamePathReplacementCannotReceiveDestroyedOwnerCompletion)
{
	InitializeDObjectSystem();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	std::mutex Mutex;
	std::condition_variable Condition;
	bool bEntered = false;
	bool bRelease = false;
	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests(
		[&](uint64, Durin::ETexture2DCompilationPhase Phase) {
			if (Phase != Durin::ETexture2DCompilationPhase::Building) return;
			std::unique_lock Lock(Mutex);
			if (bEntered) return;
			bEntered = true;
			Condition.notify_all();
			Condition.wait(Lock, [&] { return bRelease; });
		});

	auto MakeRequest = [](uint64 Hash) {
		Durin::FByteBuffer SourcePixels = Durin::FByteBuffer(4);
		SourcePixels[0] = static_cast<std::byte>(Hash);
		Durin::Image::FImage SourceImage;
		auto ImageResult23 = Durin::Image::FImage::TryCreate({.Width = 1, .Height = 1,
			.Format = Durin::Image::ERawImageFormat::RGBA8}, std::move(SourcePixels));
		EXPECT_TRUE(ImageResult23);
		if (ImageResult23) SourceImage = std::move(*ImageResult23);
		Durin::FTextureSource Source;
		EXPECT_TRUE(Source.Init2D(SourceImage.GetView(), 4));
		return Durin::FTexture2DCompilationRequest{
			.Build = Durin::MakeTexture2DBuildRequest(Source, {.Usage = static_cast<Durin::ETextureUsage>(255)}).value(),
			.Priority = Durin::ETexture2DCompilationPriority::Interactive};
	};

	auto* First = Durin::NewObject<Durin::DTexture2D>(
		Durin::GetTransientPackage(), Durin::FName("ReusedTextureCompileTarget"));
	ASSERT_NE(First, nullptr);
	const Durin::FObjectKey FirstHandle = Durin::FObjectKey(First);
	std::optional<Durin::FTextureOperationResult> FirstResult;
	ASSERT_TRUE(First->BeginCachePlatformData(MakeRequest(41),
		[&](Durin::FTextureOperationResult Result) {
			FirstResult = std::move(Result);
		}));
	{
		std::unique_lock Lock(Mutex);
		ASSERT_TRUE(Condition.wait_for(
			Lock, std::chrono::seconds(5), [&] { return bEntered; }));
	}
	Durin::MarkAsGarbage(First);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(FirstHandle), nullptr);

	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
	auto* Replacement = Durin::NewObject<Durin::DTexture2D>(
		Durin::GetTransientPackage(), Durin::FName("ReusedTextureCompileTarget"));
	ASSERT_NE(Replacement, nullptr);
	EXPECT_NE(Durin::FObjectKey(Replacement), FirstHandle);
	std::optional<Durin::FTextureOperationResult> ReplacementResult;
	ASSERT_TRUE(Replacement->BeginCachePlatformData(MakeRequest(73),
		[&](Durin::FTextureOperationResult Result) {
			ReplacementResult = std::move(Result);
		}));
	{
		std::lock_guard Lock(Mutex);
		bRelease = true;
		Condition.notify_all();
	}
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(FirstResult.has_value());
	EXPECT_EQ(FirstResult->Status, Durin::ETextureCompilationStatus::Canceled);
	ASSERT_TRUE(ReplacementResult.has_value());
	EXPECT_EQ(ReplacementResult->Status, Durin::ETextureCompilationStatus::Failed);
	const auto Diagnostic = Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Replacement);
	EXPECT_EQ(Diagnostic.Diagnostic, "Texture2D build settings are invalid.");
	EXPECT_EQ(Diagnostic.AssetIdentity, Replacement->GetObjectPath());
	EXPECT_EQ(Durin::FAssetCompilingManager::Get().GetNumRemainingAssets(), 0u);
}

TEST(FVolumeTextureTests, RejectsInvalidMipFilterBeforeSourceReplacement)
{
	InitializeDObjectSystem();
	Durin::FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	Durin::FVolumeTextureSourceData Source{
		.Width = 1, .Height = 1, .Depth = 1,
		.Format = Durin::EVolumeTextureFormat::R8_UNORM};
	ASSERT_TRUE(Source.SetVoxelBytes(Durin::FByteBuffer(1, std::byte{17})));
	auto PreparedSource = Durin::PrepareVolumeTextureSource(Source);
	ASSERT_TRUE(PreparedSource);
	auto* Texture = Durin::NewObject<Durin::DVolumeTexture>();
	ASSERT_NE(Texture, nullptr);
	Texture->SetSource(std::move(*PreparedSource));
	const auto Identity = Texture->GetSource().GetIdentity();
	const auto Result = Texture->CachePlatformData({
		.Source = Durin::PrepareVolumeTextureSource(Source).value(),
		.Settings = {.MipFilter = static_cast<Durin::EVolumeTextureMipFilter>(255)}}, {});
	EXPECT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, Durin::ETextureBuildOperationFailure::InvalidInput);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_EQ(Texture->GetBuildSettings().MipFilter, Durin::EVolumeTextureMipFilter::Box);
	EXPECT_EQ(Texture->GetPlatformData(), nullptr);
}

TEST(FTextureCubeTests, RecipeReturnsValuesAndOwnedDiagnostics)
{
	InitializeDObjectSystem();
	FCacheLogCapture BuildLog("TextureCompressor");
	Durin::FTextureCubeFaceImages Faces;
	const Durin::FTextureCubeBuildInput LDRRequest{
		.Pixels = Durin::FTextureCubeLDRBuildInput{.FaceImages = std::cref(Faces)}};
	const auto InvalidLDR = Durin::BuildTextureCube(LDRRequest);
	ASSERT_FALSE(InvalidLDR);
	EXPECT_EQ(InvalidLDR.error(), "TextureCube canonical build request is invalid.");
	EXPECT_TRUE(BuildLog.empty());

	BuildLog.Reset();
	const Durin::Image::FImage InvalidPanorama;
	const auto InvalidHDR = Durin::BuildTextureCube({.Pixels = Durin::FTextureCubeHDRBuildInput{
		.Panorama = std::cref(InvalidPanorama), .FaceDimension = 1}});
	ASSERT_FALSE(InvalidHDR);
	EXPECT_EQ(InvalidHDR.error(), "HDR cube requires a single linear RGBA32F panorama.");
	EXPECT_TRUE(BuildLog.empty());

	BuildLog.Reset();
	for (auto& Face : Faces.Faces)
	{
		auto Image = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
			.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(16, std::byte{255}));
		ASSERT_TRUE(Image);
		Face = std::move(*Image);
	}
	Faces.SourceChannelCount = 4;
	auto LDR = Durin::BuildTextureCube(LDRRequest);
	ASSERT_TRUE(LDR);
	EXPECT_TRUE(LDR->IsValid());
	EXPECT_EQ(LDR->Faces[0].Mips.size(), 2u);
	EXPECT_TRUE(BuildLog.empty());

	auto Panorama = Durin::Image::FImage::TryCreate({.Width = 4, .Height = 2,
		.Format = Durin::Image::ERawImageFormat::RGBA32F,
		.GammaSpace = Durin::Image::EImageGammaSpace::Linear}, Durin::FByteBuffer(4 * 2 * 16));
	ASSERT_TRUE(Panorama);
	auto HDR = Durin::BuildTextureCube({.Pixels = Durin::FTextureCubeHDRBuildInput{
		.Panorama = std::cref(*Panorama), .FaceDimension = 1}});
	ASSERT_TRUE(HDR);
	EXPECT_TRUE(HDR->IsValid());
	EXPECT_TRUE(BuildLog.empty());
}

TEST(FVolumeTextureTests, RecipeReturnsValuesAndOwnedDiagnostics)
{
	InitializeDObjectSystem();
	FCacheLogCapture BuildLog("TextureCompressor");
	Durin::FVolumeTextureSourceData Source;
	const auto InvalidSource = Durin::BuildVolumeTexture({.SourceData = std::cref(Source)});
	ASSERT_FALSE(InvalidSource);
	EXPECT_EQ(InvalidSource.error(), "Volume texture build source, settings, or target is incompatible.");
	EXPECT_TRUE(BuildLog.empty());

	Source.Width = Source.Height = Source.Depth = 2;
	ASSERT_TRUE(Source.SetVoxelBytes(Durin::FByteBuffer(8, std::byte{42})));
	BuildLog.Reset();
	const auto InvalidSettings = Durin::BuildVolumeTexture({.SourceData = std::cref(Source),
		.Settings = {.MipFilter = static_cast<Durin::EVolumeTextureMipFilter>(255)}});
	ASSERT_FALSE(InvalidSettings);
	EXPECT_EQ(InvalidSettings.error(), "Volume texture build requires valid source with matching output format and box filtering.");
	EXPECT_TRUE(BuildLog.empty());

	BuildLog.Reset();
	auto Built = Durin::BuildVolumeTexture({.SourceData = std::cref(Source)});
	ASSERT_TRUE(Built);
	EXPECT_TRUE(Built->IsValid());
	ASSERT_EQ(Built->Mips.size(), 2u);
	EXPECT_EQ(Built->Mips.back().Voxels.GetBytes()[0], std::byte{42});
	EXPECT_TRUE(BuildLog.empty());
}

TEST(FVolumeTextureTests, BuildsDeterministicOddThreeAxisMipChain)
{
	Durin::FVolumeTextureSourceData Source;
	Source.Width = 3;
	Source.Height = 3;
	Source.Depth = 3;
	Source.Format = Durin::EVolumeTextureFormat::R8_UNORM;
	Durin::FByteBuffer Voxels(27);
	for (size_t Index = 0; Index < Voxels.size(); ++Index)
		Voxels[Index] = static_cast<std::byte>(Index);
	ASSERT_TRUE(Source.SetVoxelBytes(Voxels));
	const Durin::FVolumeTextureBuildSettings Settings{};
	const auto FirstBuild = Durin::VolumeTextureMipGenerator::GenerateMipChain(
		Source, Settings);
	ASSERT_TRUE(FirstBuild) << FirstBuild.error();
	const auto SecondBuild = Durin::VolumeTextureMipGenerator::GenerateMipChain(
		Source, Settings);
	ASSERT_TRUE(SecondBuild) << SecondBuild.error();
	const auto& First = *FirstBuild;
	const auto& Second = *SecondBuild;
	ASSERT_EQ(First.Mips.size(), 2u);
	EXPECT_EQ(First.Mips[1].Width, 1u);
	EXPECT_EQ(First.Mips[1].Height, 1u);
	EXPECT_EQ(First.Mips[1].Depth, 1u);
	EXPECT_TRUE(std::ranges::equal(First.Mips[1].Voxels, (Durin::FByteBuffer{std::byte{7}})));
	EXPECT_TRUE(std::ranges::equal(First.Mips[0].Voxels, Second.Mips[0].Voxels));
	EXPECT_TRUE(std::ranges::equal(First.Mips[1].Voxels, Second.Mips[1].Voxels));
}

TEST(FVolumeTextureTests, AuthoredVoxelsHaveDistinctAtomicReflectionIdentity)
{
	Durin::FProperty* Property = Durin::FVolumeTextureSourceData::StaticStruct()
		->FindPropertyByName("Voxels", Durin::EPropertyScope::DeclaredOnly);
	ASSERT_NE(Property, nullptr);
	EXPECT_EQ(Property->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::BulkData);
	Durin::FProperty* SchemaProperty = Durin::FVolumeTextureSourceData::StaticStruct()
		->FindPropertyByName("PayloadSchemaVersion", Durin::EPropertyScope::DeclaredOnly);
	ASSERT_NE(SchemaProperty, nullptr);
	EXPECT_EQ(SchemaProperty->GetKind(), Durin::DurinCodeGen::EPropertyGenFlags::UInt32);
}

TEST(FVolumeTextureTests, PayloadRoundTripsAndRejectsCorruption)
{
	Durin::FVolumeTextureSourceData Source{
		.Width = 2, .Height = 2, .Depth = 2,
		.Format = Durin::EVolumeTextureFormat::R8_UNORM};
	const std::array Voxels{std::byte{0}, std::byte{32}, std::byte{64}, std::byte{96},
		std::byte{128}, std::byte{160}, std::byte{192}, std::byte{255}};
	ASSERT_TRUE(Source.SetVoxelBytes(Voxels));
	const auto MipBuild = Durin::VolumeTextureMipGenerator::GenerateMipChain(
		Source, {});
	ASSERT_TRUE(MipBuild) << MipBuild.error();
	auto Platform = std::move(*MipBuild);
	Durin::FByteBuffer Bytes;
	Durin::FCanonicalMemoryWriter Writer(Bytes, Durin::EArchivePurpose::DerivedDataPayload,
		{.Target = {"Win64", "Game"}});
	Platform.Serialize(Writer);
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	EXPECT_EQ(Durin::FXxHash128::HashBuffer(Bytes).ToString(),
		"a418f4892e88c766cfe502c9a91adf84");
	EXPECT_EQ(Bytes.size(), 177u);
	Durin::FVolumeTexturePlatformData Decoded;
	Durin::FCanonicalMemoryReader Reader(Bytes, Durin::EArchivePurpose::DerivedDataPayload,
		{.Target = {"Win64", "Game"}});
	Decoded.Serialize(Reader);
	ASSERT_TRUE(Durin::RequireArchiveEnd(Reader)) << Reader.GetError();
	EXPECT_TRUE(std::ranges::equal(Decoded.Mips.back().Voxels, Platform.Mips.back().Voxels));
	Bytes.back() ^= std::byte{1};
	Durin::FVolumeTexturePlatformData Discarded;
	Durin::FCanonicalMemoryReader CorruptReader(Bytes,
		Durin::EArchivePurpose::DerivedDataPayload, {.Target = {"Win64", "Game"}});
	Discarded.Serialize(CorruptReader);
	EXPECT_TRUE(CorruptReader.IsError());
	EXPECT_NE(CorruptReader.GetError().find("checksum"), std::string::npos);
}

TEST(FVolumeTextureTests, DdcBuildIsStableAndKeySensitive)
{
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "VolumeTextureBuildDdc");
	Durin::FVolumeTextureSourceData Source{
		.Width = 2, .Height = 2, .Depth = 2,
		.Format = Durin::EVolumeTextureFormat::R8_UNORM};
	std::array Voxels{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4},
		std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8}};
	ASSERT_TRUE(Source.SetVoxelBytes(Voxels));
	EXPECT_TRUE(Source.IsValid());
	Source.PayloadSchemaVersion = Durin::VolumeTextureSourcePayloadSchemaVersion + 1;
	EXPECT_FALSE(Source.IsValid());
	std::unique_ptr<Durin::FVolumeTexturePlatformData> Rejected;
	std::string SchemaError;
	auto InvalidSource = Durin::PrepareVolumeTextureSource(Source);
	EXPECT_FALSE(InvalidSource);
	auto BuildResult3 = Durin::BuildVolumeTextureDetached({});
	SchemaError = (BuildResult3 ? std::string{} : FormatTextureBuildOperationError(BuildResult3.error()));
	Rejected = BuildResult3 ? std::make_unique<Durin::FVolumeTexturePlatformData>(std::move(*BuildResult3)) : std::unique_ptr<Durin::FVolumeTexturePlatformData>{};
	EXPECT_FALSE(BuildResult3) << (BuildResult3 ? std::string{} : FormatTextureBuildOperationError(BuildResult3.error()));
	EXPECT_FALSE(SchemaError.empty());
	Source.PayloadSchemaVersion = Durin::VolumeTextureSourcePayloadSchemaVersion;
	const Durin::FVolumeTextureBuildKeyInput KeyInput{
		.CanonicalSourceIdentity = Source.GetIdentity(),
		.Width = Source.Width,
		.Height = Source.Height,
		.Depth = Source.Depth,
		.Settings = {},
		.BuilderVersion = Durin::ITextureCompressorModule::Get()->GetBuildVersion(Durin::ETextureBuildKind::VolumeTexture),
		.TargetPlatform = Durin::ECookTargetPlatform::Win64,
		.TargetProfile = Durin::ECookTargetProfile::Game};
	std::string KeyError;
	EXPECT_TRUE(Durin::Testing::BuildVolumeTextureDerivedDataKey(
		KeyInput, KeyError).IsValid()) << KeyError;
	std::unique_ptr<Durin::FVolumeTexturePlatformData> First;
	std::unique_ptr<Durin::FVolumeTexturePlatformData> Second;
	std::string Error;
	auto PreparedSource = Durin::PrepareVolumeTextureSource(Source);
	ASSERT_TRUE(PreparedSource);
	PreparedSource->ReleaseSourceMemory();
	const auto Probe = Durin::Testing::AttachBuildSourceReadProbe(*PreparedSource, PreparedSource->GetBulkData(), "Payload");
	ASSERT_TRUE(Probe);
	const Durin::FVolumeTextureBuildRequest Request{.Source = std::move(*PreparedSource)};
	auto BuildResult4 = Durin::BuildVolumeTextureDetached(Request);
	Error = (BuildResult4 ? std::string{} : FormatTextureBuildOperationError(BuildResult4.error()));
	First = BuildResult4 ? std::make_unique<Durin::FVolumeTexturePlatformData>(std::move(*BuildResult4)) : std::unique_ptr<Durin::FVolumeTexturePlatformData>{};
	ASSERT_TRUE(BuildResult4) << (BuildResult4 ? std::string{} : FormatTextureBuildOperationError(BuildResult4.error()));
	EXPECT_EQ(Probe->GetReadStats().RequestCount, 1u);
	Request.Source.ReleaseSourceMemory();
	FCacheLogCapture CacheLog;
	auto BuildResult5 = Durin::BuildVolumeTextureDetached(Request);
	Error = (BuildResult5 ? std::string{} : FormatTextureBuildOperationError(BuildResult5.error()));
	Second = BuildResult5 ? std::make_unique<Durin::FVolumeTexturePlatformData>(std::move(*BuildResult5)) : std::unique_ptr<Durin::FVolumeTexturePlatformData>{};
	ASSERT_TRUE(BuildResult5) << (BuildResult5 ? std::string{} : FormatTextureBuildOperationError(BuildResult5.error()));
	EXPECT_TRUE(std::ranges::equal(First->Mips.front().Voxels, Second->Mips.front().Voxels));
	const auto Key = Durin::Testing::BuildVolumeTextureDerivedDataKey(KeyInput, KeyError);
	EXPECT_EQ(Probe->GetReadStats().RequestCount, 1u);

	const auto CachePath = std::filesystem::path(Durin::FPaths::DerivedDataCacheDir())
						   / "records" / "v5" / "VolumeTexture" / Key.ToString().substr(0, 2)
						   / (Key.ToString() + ".bin");
	Durin::FByteBuffer CachedBytes;
	auto CachedBytesRead = Durin::FFileHelper::LoadFileToArray(CachePath);
	ASSERT_TRUE(CachedBytesRead) << CachedBytesRead.error().GetMessage();
	CachedBytes = std::move(*CachedBytesRead);
	CachedBytes.push_back(std::byte{1});
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(CachedBytes, CachePath));
	std::unique_ptr<Durin::FVolumeTexturePlatformData> Recovered;
	EXPECT_TRUE(CacheLog.empty());
	CacheLog.Reset();
	auto BuildResult6 = Durin::BuildVolumeTextureDetached(Request);
	Error = (BuildResult6 ? std::string{} : FormatTextureBuildOperationError(BuildResult6.error()));
	Recovered = BuildResult6 ? std::make_unique<Durin::FVolumeTexturePlatformData>(std::move(*BuildResult6)) : std::unique_ptr<Durin::FVolumeTexturePlatformData>{};
	ASSERT_TRUE(BuildResult6) << (BuildResult6 ? std::string{} : FormatTextureBuildOperationError(BuildResult6.error()));
	EXPECT_EQ(Probe->GetReadStats().RequestCount, 2u);
	EXPECT_TRUE(std::ranges::equal(Recovered->Mips.front().Voxels, First->Mips.front().Voxels));

	EXPECT_TRUE(Error.empty());
	CacheLog.Reset();
	Request.Source.ReleaseSourceMemory();
	auto BuildResult7 = Durin::BuildVolumeTextureDetached(Request);
	Error = (BuildResult7 ? std::string{} : FormatTextureBuildOperationError(BuildResult7.error()));
	Second = BuildResult7 ? std::make_unique<Durin::FVolumeTexturePlatformData>(std::move(*BuildResult7)) : std::unique_ptr<Durin::FVolumeTexturePlatformData>{};
	ASSERT_TRUE(BuildResult7) << (BuildResult7 ? std::string{} : FormatTextureBuildOperationError(BuildResult7.error()));
	EXPECT_EQ(Probe->GetReadStats().RequestCount, 2u);

	EXPECT_TRUE(CacheLog.empty());
	const Durin::FVolumeTextureBuildRequest Captured = Request;
	Voxels[0] = std::byte{9};
	ASSERT_TRUE(Source.SetVoxelBytes(Voxels));
	std::unique_ptr<Durin::FVolumeTexturePlatformData> Changed;
	auto BuildResult8 = Durin::BuildVolumeTextureDetached({.Source = Durin::PrepareVolumeTextureSource(Source).value()});
	Error = (BuildResult8 ? std::string{} : FormatTextureBuildOperationError(BuildResult8.error()));
	Changed = BuildResult8 ? std::make_unique<Durin::FVolumeTexturePlatformData>(std::move(*BuildResult8)) : std::unique_ptr<Durin::FVolumeTexturePlatformData>{};
	ASSERT_TRUE(BuildResult8) << (BuildResult8 ? std::string{} : FormatTextureBuildOperationError(BuildResult8.error()));
	EXPECT_NE(First->Mips.front().Voxels[0], Changed->Mips.front().Voxels[0]);
	auto OldGeneration = Durin::BuildVolumeTextureDetached(Captured);
	ASSERT_TRUE(OldGeneration);
	EXPECT_EQ(Probe->GetReadStats().RequestCount, 2u);
	EXPECT_EQ(OldGeneration->Mips.front().Voxels[0], std::byte{1});
}

TEST(FVolumeTextureTests, PackageReloadCookAndFailedReplacementAreTransactional)
{
	std::optional<Durin::UnifiedError::FError> CookedLoadError;
	std::optional<Durin::UnifiedError::FError> LoadedError;
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	Durin::FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "VolumeTextureAssetDdc");
	Durin::FVolumeTextureSourceData Source{
		.Width = 2, .Height = 2, .Depth = 2,
		.Format = Durin::EVolumeTextureFormat::R8_UNORM};
	const std::array Voxels{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4},
		std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8}};
	ASSERT_TRUE(Source.SetVoxelBytes(Voxels));
	std::unique_ptr<Durin::FVolumeTexturePlatformData> Product;
	std::string Error;
	auto BuildResult9 = Durin::BuildVolumeTextureDetached({.Source = Durin::PrepareVolumeTextureSource(Source).value()});
	Error = (BuildResult9 ? std::string{} : FormatTextureBuildOperationError(BuildResult9.error()));
	Product = BuildResult9 ? std::make_unique<Durin::FVolumeTexturePlatformData>(std::move(*BuildResult9)) : std::unique_ptr<Durin::FVolumeTexturePlatformData>{};
	ASSERT_TRUE(BuildResult9) << (BuildResult9 ? std::string{} : FormatTextureBuildOperationError(BuildResult9.error()));
	ASSERT_NE(Product, nullptr);
	const Durin::FVolumeTexturePlatformData Expected = *Product;

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureImportTests/VolumePackage", AssetPath));
	Durin::DVolumeTexture* Texture = nullptr;
	const auto Created = Durin::CreatePackageLeafAssetForTesting(AssetPath, Texture);
	ASSERT_TRUE(Created) << Created.Message;
	ASSERT_NE(Texture, nullptr);
	auto PreparedTextureSource = Durin::PrepareVolumeTextureSource(Source);
	ASSERT_TRUE(PreparedTextureSource);
	Texture->SetSource(std::move(*PreparedTextureSource));
	Texture->SetBuildSettings({});
	Texture->SetPlatformData(
		std::make_unique<Durin::FVolumeTexturePlatformData>(*Product));
	Texture->UpdateResource();
	const auto ValidPlatformDataIdentity = Texture->GetPlatformDataShared();
	ASSERT_NE(Texture->GetPlatformData(), nullptr);
	EXPECT_FALSE(Durin::PrepareVolumeTextureSource({}));
	EXPECT_EQ(Texture->GetPlatformDataShared(), ValidPlatformDataIdentity);
	ASSERT_NE(Texture->GetPlatformData(), nullptr);
	EXPECT_TRUE(std::ranges::equal(Texture->GetPlatformData()->Mips.front().Voxels,
		Expected.Mips.front().Voxels));
	auto Saved = Durin::SavePackageDetailed(Texture->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Texture = nullptr;
	const auto Loaded = Durin::LoadObject<Durin::DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), nullptr, &LoadedError);
	Texture = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	ASSERT_NE(Texture, nullptr);
	ASSERT_TRUE(Texture->FinishCachePlatformData());
	ASSERT_NE(Texture->GetPlatformData(), nullptr);
	EXPECT_TRUE(std::ranges::equal(Texture->GetPlatformData()->Mips.front().Voxels,
		Expected.Mips.front().Voxels));

	const std::filesystem::path CookRoot = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "VolumeTextureCook");
	Durin::Testing::RemoveTestWorkDirectory(CookRoot);
	Durin::FCookContext Cook(
		Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage("/Game/CookedVolume", (*Texture).GetPackage())) << Error;
	ASSERT_TRUE(Durin::PublishCookContext(Cook, CookRoot)) << Error;
	EXPECT_FALSE(std::filesystem::exists(CookRoot / "Game/CookedVolume.dbulk"));
	Durin::FAssetPackageInspection CookedInspection;
	Durin::FPackagePath CookedInspectionPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreateProjectContent(
		"/Game/CookedVolume", CookedInspectionPath));
	ASSERT_TRUE(Durin::InspectAssetPackage(
		(CookRoot / "Game/CookedVolume.dasset").generic_string(),
		CookedInspectionPath, CookedInspection));
	EXPECT_NE(CookedInspection.FindField("PlatformData"), nullptr);
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Texture = nullptr;
	Durin::Testing::FScopedAssetRuntimeForTests AssetRuntime;
	Durin::Testing::RegisterMountPointForTests(
		"/Game/", (CookRoot / "Game").generic_string() + "/");
	ASSERT_TRUE(AssetRuntime.RestartCooked(CookRoot));
	ASSERT_TRUE(Durin::InitializeTaskScheduler(2));
	ASSERT_TRUE(Durin::InitializeGameThreadTaskExecutor());
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	Durin::FPackagePath CookedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/CookedVolume", CookedPath));
	Durin::DVolumeTexture* CookedTexture = nullptr;
	const auto CookedLoad =
		Durin::LoadObject<Durin::DVolumeTexture>(Durin::Testing::MakeTopLevelAssetObjectPathForTests(
			CookedPath, AssetPath.GetPackageName()), nullptr, &CookedLoadError);
		CookedTexture = CookedLoad;
	ASSERT_TRUE(CookedLoad) << (CookedLoadError ? CookedLoadError->ToString() : "");
	ASSERT_NE(CookedTexture, nullptr);
	const auto BulkStateBeforeGet = CookedTexture->GetCookedPlatformData().GetState();
	const auto PlatformBeforeGetIdentity = CookedTexture->GetPlatformDataShared();
	const Durin::DVolumeTexture& ConstTexture = *CookedTexture;
	EXPECT_EQ(ConstTexture.GetPlatformData(), nullptr);
	EXPECT_EQ(ConstTexture.GetPlatformData(), nullptr);
	EXPECT_FALSE(CookedTexture->HasPlatformData());
	EXPECT_EQ(CookedTexture->GetCookedPlatformData().GetState(), BulkStateBeforeGet);
	EXPECT_EQ(CookedTexture->GetPlatformDataShared(), PlatformBeforeGetIdentity);
	ASSERT_TRUE(static_cast<Durin::DTexture&>(*CookedTexture).FinishCachePlatformData());
	ASSERT_NE(CookedTexture->GetPlatformData(), nullptr);
	const auto* InstalledPlatform = CookedTexture->GetPlatformData();
	const auto InstalledPlatformDataIdentity = CookedTexture->GetPlatformDataShared();
	ASSERT_TRUE(static_cast<Durin::DTexture&>(*CookedTexture).FinishCachePlatformData());
	EXPECT_EQ(CookedTexture->GetPlatformData(), InstalledPlatform);
	EXPECT_EQ(CookedTexture->GetPlatformDataShared(), InstalledPlatformDataIdentity);
	auto* MissingPlatform = Durin::NewObject<Durin::DVolumeTexture>();
	EXPECT_FALSE(MissingPlatform->FinishCachePlatformData());
	EXPECT_EQ(MissingPlatform->GetPlatformData(), nullptr);
	EXPECT_FALSE(CookedTexture->GetSource().IsValid());
	EXPECT_TRUE(std::ranges::equal(CookedTexture->GetPlatformData()->Mips.front().Voxels,
		Expected.Mips.front().Voxels));
	ASSERT_TRUE(Durin::UnloadPackage(CookedPath));
	ASSERT_TRUE(AssetRuntime.Restore());
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FVolumeTextureTests, Large128CubedSourcePlansSavesAndReloadsAsAtomicBulkData)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	std::optional<Durin::UnifiedError::FError> WarmLoadedError;
	InitializeDObjectSystem();
	InitializeTextureImportMount();
	Durin::FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "VolumeTextureLargeBlobDdc");
	Durin::FVolumeTextureSourceData Source;
	Source.Width = 128;
	Source.Height = 128;
	Source.Depth = 128;
	Source.Format = Durin::EVolumeTextureFormat::R8_UNORM;
	Durin::FByteBuffer Voxels(128ull * 128 * 128);
	for (size_t Index = 0; Index < Voxels.size(); ++Index)
		Voxels[Index] = static_cast<std::byte>((Index * 37) & 0xff);
	ASSERT_TRUE(Source.SetVoxelBytes(Voxels));

	const auto MipBuild = Durin::VolumeTextureMipGenerator::GenerateMipChain(
		Source, {});
	ASSERT_TRUE(MipBuild) << MipBuild.error();
	auto Platform = std::move(*MipBuild);
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureImportTests/LargeVolumeBlob", AssetPath));
	Durin::DVolumeTexture* Texture = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(AssetPath, Texture));
	auto PreparedTextureSource = Durin::PrepareVolumeTextureSource(Source);
	ASSERT_TRUE(PreparedTextureSource);
	ASSERT_TRUE(PreparedTextureSource->Recompress(Durin::ETextureSourceCompression::Raw));
	Texture->SetSource(std::move(*PreparedTextureSource));
	Texture->SetBuildSettings({});
	Texture->SetPlatformData(
		std::make_unique<Durin::FVolumeTexturePlatformData>(Platform));
	Texture->UpdateResource();

	Durin::FDefaultDeltaPlan Plan;
	Durin::FDefaultDeltaDiagnostic Diagnostic;
	ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
		Texture, Durin::EDefaultDeltaMode::Enabled, Plan, &Diagnostic))
		<< "reason=" << static_cast<int>(Diagnostic.Reason)
		<< " path=" << Diagnostic.LogicalPath;
	EXPECT_LT(Plan.FieldCount, 100u);
	Durin::FDefaultDeltaPlan NoDeltaPlan;
	ASSERT_TRUE(Durin::BuildDefaultDeltaPlan(
		Texture, Durin::EDefaultDeltaMode::NoDelta, NoDeltaPlan, &Diagnostic))
		<< "reason=" << static_cast<int>(Diagnostic.Reason)
		<< " path=" << Diagnostic.LogicalPath;
	EXPECT_LT(NoDeltaPlan.FieldCount, 100u);
	auto Saved = Durin::SavePackageDetailed(Texture->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	const Durin::FPackageCatalogEntry SavedData = Durin::FindPackageExact(AssetPath);
	ASSERT_TRUE(SavedData);
	Durin::FAssetPackageInspection Inspection;
	ASSERT_TRUE(Durin::InspectAssetPackage(SavedData->PhysicalPath, Inspection));
	const auto Descriptors = Durin::InspectEditorBulkDataStorageDescriptors(Inspection);
	ASSERT_TRUE(Descriptors);
	ASSERT_EQ(Descriptors->size(), 1u);
	EXPECT_EQ(Descriptors->front().StorageKind, Durin::EPackageBulkStorageKind::External);
	EXPECT_EQ(Descriptors->front().LogicalByteCount, Voxels.size());
	EXPECT_EQ(Descriptors->front().ContentHash, Durin::FXxHash128::HashBuffer(Voxels));
	std::vector<std::filesystem::path> EditorBulkDataFiles;
	{
		auto ValueResult = Durin::InspectEditorBulkDataCompanionPaths(SavedData->PhysicalPath, Inspection);
		ASSERT_TRUE(ValueResult);
		EditorBulkDataFiles = std::move(*ValueResult);
	}
	ASSERT_EQ(EditorBulkDataFiles.size(), 1u);
	EXPECT_TRUE(std::filesystem::is_regular_file(EditorBulkDataFiles.front()));
	EXPECT_LT(std::filesystem::file_size(SavedData->PhysicalPath), 256ull * 1024);
	EXPECT_EQ(std::filesystem::file_size(EditorBulkDataFiles.front()),
		Voxels.size());
	const std::filesystem::path OrphanCompanion =
		std::filesystem::path(SavedData->PhysicalPath).parent_path()
		/ (std::filesystem::path(SavedData->PhysicalPath).stem().string()
			+ ".orphan.dbulk");
	std::filesystem::copy_file(EditorBulkDataFiles.front(), OrphanCompanion,
		std::filesystem::copy_options::overwrite_existing);
	const auto Orphans = Durin::InspectOrphanedEditorBulkDataCompanionPaths(SavedData->PhysicalPath, Inspection);
	ASSERT_TRUE(Orphans);
	EXPECT_TRUE(Orphans->empty());
	EXPECT_TRUE(std::filesystem::is_regular_file(OrphanCompanion));
	std::filesystem::remove(OrphanCompanion);
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Texture = nullptr;
	const std::filesystem::path HeldCompanion =
		EditorBulkDataFiles.front().generic_string() + ".held";
	std::filesystem::rename(EditorBulkDataFiles.front(), HeldCompanion);
	const auto MissingLoad =
		Durin::LoadObject<Durin::DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		Texture = MissingLoad;
	EXPECT_FALSE(MissingLoad);
	EXPECT_EQ(Texture, nullptr);
	std::filesystem::rename(HeldCompanion, EditorBulkDataFiles.front());
	Durin::FByteBuffer CompanionBytes;
	auto CompanionBytesRead = Durin::FFileHelper::LoadFileToArray(EditorBulkDataFiles.front());
	ASSERT_TRUE(CompanionBytesRead) << CompanionBytesRead.error().GetMessage();
	CompanionBytes = std::move(*CompanionBytesRead);
	Durin::FByteBuffer CorruptCompanion = CompanionBytes;
	CorruptCompanion.back() ^= std::byte{1};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		std::as_bytes(std::span(CorruptCompanion)),
		EditorBulkDataFiles.front().generic_string()));
	const auto CorruptLoad =
		Durin::LoadObject<Durin::DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		Texture = CorruptLoad;
	EXPECT_FALSE(CorruptLoad);
	EXPECT_EQ(Texture, nullptr);
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		std::as_bytes(std::span(CompanionBytes)),
		EditorBulkDataFiles.front().generic_string()));
	const auto Loaded = Durin::LoadObject<Durin::DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), nullptr, &LoadedError);
	Texture = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	ASSERT_NE(Texture, nullptr);
	ASSERT_TRUE(Texture->FinishCachePlatformData()); // Populate DDC before testing a separate warm load.
	ASSERT_TRUE(Durin::UnloadPackage(
		AssetPath, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	Texture = nullptr;
	const auto WarmLoaded =
		Durin::LoadObject<Durin::DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), nullptr, &WarmLoadedError);
		Texture = WarmLoaded;
	ASSERT_TRUE(WarmLoaded) << (WarmLoadedError ? WarmLoadedError->ToString() : "");
	ASSERT_NE(Texture, nullptr);
	ASSERT_TRUE(Texture->FinishCachePlatformData());
	const Durin::FPackageResourceHandle WarmResource =
		Durin::GetPackageResourceManager().FindPackage(AssetPath.ToString());
	ASSERT_TRUE(WarmResource);
	EXPECT_EQ(WarmResource->GetReadStats().RequestCount, 0u);
	EXPECT_TRUE(std::ranges::equal(
		Texture->GetSource().GetMipData().GetData(), Source.GetVoxelBytes()));
	EXPECT_EQ(Texture->GetSource().GetCompression(), Durin::ETextureSourceCompression::Raw);
	EXPECT_EQ(WarmResource->GetReadStats().RequestCount, 1u);
	Texture = nullptr;
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
	EXPECT_FALSE(std::filesystem::exists(EditorBulkDataFiles.front()));
}

TEST(FVolumeTextureTests, BuildsAllPortableFormatsAcrossDegenerateAxes)
{
	const std::array Formats{
		Durin::EVolumeTextureFormat::R8_UNORM,
		Durin::EVolumeTextureFormat::RG8_UNORM,
		Durin::EVolumeTextureFormat::RGBA8_UNORM,
		Durin::EVolumeTextureFormat::R16_FLOAT,
		Durin::EVolumeTextureFormat::RGBA16_FLOAT};
	const std::array<uint32, 5> BytesPerVoxel{1, 2, 4, 2, 8};
	for (size_t Index = 0; Index < Formats.size(); ++Index)
	{
		Durin::FVolumeTextureSourceData Source;
		Source.Width = 1;
		Source.Height = 3;
		Source.Depth = 5;
		Source.Format = Formats[Index];
		const Durin::FByteBuffer Voxels(15 * BytesPerVoxel[Index], std::byte{0});
		ASSERT_TRUE(Source.SetVoxelBytes(Voxels));
		Durin::FVolumeTextureBuildSettings Settings;
		Settings.OutputFormat = Formats[Index];
		std::string Error;
		const auto MipBuild = Durin::VolumeTextureMipGenerator::GenerateMipChain(
			Source, Settings);
		Error = MipBuild ? std::string{} : MipBuild.error();
		ASSERT_TRUE(MipBuild) << Error;
		auto Platform = std::move(*MipBuild);
		ASSERT_EQ(Platform.Mips.size(), 3u);
		const std::array<uint32, 3> MiddleExtent{
			Platform.Mips[1].Width, Platform.Mips[1].Height, Platform.Mips[1].Depth};
		const std::array<uint32, 3> TailExtent{
			Platform.Mips[2].Width, Platform.Mips[2].Height, Platform.Mips[2].Depth};
		EXPECT_EQ(MiddleExtent, (std::array<uint32, 3>{1, 1, 2}));
		EXPECT_EQ(TailExtent, (std::array<uint32, 3>{1, 1, 1}));
		EXPECT_TRUE(Platform.IsValid());
	}
}

TEST(FTexture2DTests, StandardTranslationFeedsDetachedNormalizedBuildProduct)
{
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "NormalizedTexture2DBuildDdc");
	Durin::FTextureSource SourceData;
	const Durin::FByteView TransparentPngData =
		std::as_bytes(std::span{TransparentPngBytes});
	{
		auto SourceDataResult = Durin::AssetForge::Builtins::TranslateTexture2DSource(TransparentPngData);
		ASSERT_TRUE(SourceDataResult);
		SourceData = std::move(*SourceDataResult);
	}
	ASSERT_TRUE(SourceData.IsValid());
	EXPECT_EQ(SourceData.GetWidth(), 2u);
	EXPECT_EQ(SourceData.GetHeight(), 1u);
	EXPECT_EQ(SourceData.GetSourceChannelCount(), 4u);
	EXPECT_TRUE(SourceData.HasTransparency());
	EXPECT_EQ(SourceData.GetFormat(), Durin::ETextureSourceFormat::RGBA8);

	const auto Request = Durin::MakeTexture2DBuildRequest(SourceData).value();
	const auto BuildResult =
		Durin::BuildTexture2DPlatformData(Request);
	ASSERT_TRUE(BuildResult) << Durin::FormatTexture2DBuildError(BuildResult.error());
	EXPECT_TRUE(!DecodeRequestMips(Request).empty());
	EXPECT_TRUE(BuildResult->IsValid());

	const auto InvalidResult =
		Durin::BuildTexture2DPlatformData({});
	EXPECT_FALSE(InvalidResult);
	ASSERT_FALSE(InvalidResult);
	EXPECT_EQ(InvalidResult.error().Code, Durin::ETexture2DBuildError::InvalidInput);
}

TEST(FTexture2DTests, DdcStoreFailureKeepsCompleteProductAndReportsDiagnostic)
{
	FCacheLogCapture CacheLog;
	InitializeDObjectSystem();
	const std::filesystem::path BlockedRoot =
		Durin::Testing::GetTestWorkDirectory() / "Texture2DBlockedDdcRoot";
	FScopedDerivedDataCacheRoot CacheRoot(BlockedRoot);
	const std::array<std::byte, 1> BlockingFile{std::byte{0xff}};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(BlockingFile, BlockedRoot));
	Durin::FTextureSource SourceData;
	{
		auto SourceDataResult = Durin::AssetForge::Builtins::TranslateTexture2DSource(std::as_bytes(std::span{TransparentPngBytes}));
		ASSERT_TRUE(SourceDataResult);
		SourceData = std::move(*SourceDataResult);
	}
	const auto Request = Durin::MakeTexture2DBuildRequest(SourceData).value();
	const auto BuildResult =
		Durin::BuildTexture2DPlatformData(Request);
	ASSERT_TRUE(BuildResult) << Durin::FormatTexture2DBuildError(BuildResult.error());
	EXPECT_TRUE(!DecodeRequestMips(Request).empty());
	EXPECT_TRUE(BuildResult->IsValid());
	EXPECT_EQ(CacheLog.size(), 2u);
	CacheLog.Reset();
	ASSERT_TRUE(EnsureTextureCompilingManager());
	InitializeTextureImportMount();
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/CacheWarningCompletion", Path));
	Durin::DTexture2D* Texture = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Texture));
	ASSERT_NE(Texture, nullptr);
	std::optional<Durin::FTextureOperationResult> Completion;
	uint32 CompletionCount = 0;
	ASSERT_TRUE(Texture->BeginCachePlatformData({
		.Build = Request,
		.ResultApplication = {.SourceReplacement = SourceData},
		.Priority = Durin::ETexture2DCompilationPriority::Interactive},
		[&](Durin::FTextureOperationResult Result) { ++CompletionCount; Completion = std::move(Result); }));
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	ASSERT_TRUE(Completion);
	EXPECT_EQ(CompletionCount, 1u);
	EXPECT_TRUE(Completion->Succeeded());
	EXPECT_EQ(CacheLog.size(), 2u);

	EXPECT_NE(Texture->GetPlatformData(), nullptr);
	ASSERT_TRUE(Durin::UnloadPackage(Path, Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FTexture2DTests, CanonicalImportedPixelsRoundTripThroughExternalAuthoredBulk)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	std::optional<Durin::UnifiedError::FError> WarmLoadedError;
	InitializeDObjectSystem();
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "Texture2DExternalAuthoredBulkDdc");
	const std::filesystem::path Source =
		Durin::Testing::GetTestWorkDirectory() / "Texture2DExternalAuthoredBulk.tga";
	WriteLargeTextureFixture(Source);
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureImportTests/ExternalAuthoredBulk", AssetPath));
	const Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Imported =
		Durin::AssetForge::Builtins::ImportTexture2DForTest(
			Source.generic_string(), AssetPath.GetView());
	ASSERT_TRUE(Imported) << Imported.Message;
	ASSERT_NE(Imported.Asset, nullptr);
	ASSERT_TRUE(Imported.Asset->GetSource().IsValid());
	// This case exercises companion corruption and reload, so retain external Raw storage.
	auto ExternalSource = Imported.Asset->GetSource();
	ASSERT_TRUE(ExternalSource.Recompress(Durin::ETextureSourceCompression::Raw));
	ASSERT_TRUE(Imported.Asset->ReplaceSourceStorage(std::move(ExternalSource)));
	ASSERT_TRUE(Durin::SavePackage(Imported.Asset->GetPackage()));
	const Durin::FXxHash128 ImportedIdentity =
		Imported.Asset->GetSource().GetIdentity();
	EXPECT_FALSE(ImportedIdentity.IsZero());
	EXPECT_TRUE(Imported.Asset->GetSource().GetBulkData().GetInstanceId().IsValid());

	const Durin::FPackageCatalogEntry Entry =
		Durin::FindPackageExact(AssetPath);
	ASSERT_TRUE(Entry);
	Durin::FAssetPackageInspection Inspection;
	const auto Inspected =
		Durin::InspectAssetPackage(Entry->PhysicalPath, Inspection);
	ASSERT_TRUE(Inspected) << Inspected.error();
	std::vector<Durin::FPackageBulkStorageDescriptor> Descriptors;
	{
		auto ValueResult = Durin::InspectEditorBulkDataStorageDescriptors(Inspection);
		ASSERT_TRUE(ValueResult);
		Descriptors = std::move(*ValueResult);
	}
	ASSERT_EQ(Descriptors.size(), 1u);
	EXPECT_EQ(Descriptors.front().StorageKind,
		Durin::EPackageBulkStorageKind::External);
	EXPECT_TRUE(Descriptors.front().PayloadId.IsValid());
	EXPECT_EQ(Descriptors.front().ContentHash,
		Imported.Asset->GetSource().GetBulkData().GetPayloadId());
	std::vector<std::filesystem::path> Companions;
	{
		auto ValueResult = Durin::InspectEditorBulkDataCompanionPaths(Entry->PhysicalPath, Inspection);
		ASSERT_TRUE(ValueResult);
		Companions = std::move(*ValueResult);
	}
	ASSERT_EQ(Companions.size(), 1u);
	ASSERT_TRUE(std::filesystem::is_regular_file(Companions.front()));
	Durin::FByteBuffer CompanionBytes;
	auto CompanionBytesRead = Durin::FFileHelper::LoadFileToArray(Companions.front());
	ASSERT_TRUE(CompanionBytesRead) << CompanionBytesRead.error().GetMessage();
	CompanionBytes = std::move(*CompanionBytesRead);

	const std::filesystem::path CachePath = GetTextureCachePath(*Imported.Asset);
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(std::filesystem::remove(Source));
	std::error_code IgnoredError;
	std::filesystem::remove(CachePath, IgnoredError);
	Durin::DTexture2D* LoadedTexture = nullptr;
	const auto Loaded =
		Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), nullptr, &LoadedError);
		LoadedTexture = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	ASSERT_NE(LoadedTexture, nullptr);
	EXPECT_EQ(LoadedTexture->GetSource().GetIdentity(), ImportedIdentity);
	EXPECT_FALSE(LoadedTexture->IsAsyncCacheComplete());
	EXPECT_FALSE(LoadedTexture->HasPlatformData());
	ASSERT_TRUE(LoadedTexture->FinishCachePlatformData());
	EXPECT_TRUE(LoadedTexture->HasPlatformData());

	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	LoadedTexture = nullptr;
	const auto WarmLoaded =
		Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), nullptr, &WarmLoadedError);
		LoadedTexture = WarmLoaded;
	ASSERT_TRUE(WarmLoaded) << (WarmLoadedError ? WarmLoadedError->ToString() : "");
	ASSERT_NE(LoadedTexture, nullptr);
	const Durin::FPackageResourceHandle WarmResource =
		Durin::GetPackageResourceManager().FindPackage(AssetPath.ToString());
	ASSERT_TRUE(WarmResource);
	ASSERT_TRUE(LoadedTexture->FinishCachePlatformData());
	EXPECT_EQ(WarmResource->GetReadStats().RequestCount, 0u);
	const auto WarmInput = LoadedTexture->CreateBuildRequest({}).value();
	EXPECT_EQ(WarmInput.Source.GetIdentity(), ImportedIdentity);
	EXPECT_EQ(WarmResource->GetReadStats().RequestCount, 0u);
	const auto WarmMips = DecodeRequestMips(WarmInput);
	const auto& WarmDecoded = WarmMips.front();
	EXPECT_TRUE(WarmDecoded.IsValid());
	EXPECT_EQ(WarmResource->GetReadStats().RequestCount, 1u);
	// Installing detached source must not reload or decode its package-backed payload.
	auto DetachedSource = LoadedTexture->GetSource();
	DetachedSource.ReleaseSourceMemory();
	LoadedTexture->SetSource(std::move(DetachedSource));
	EXPECT_EQ(WarmResource->GetReadStats().RequestCount, 1u);
	EXPECT_EQ(LoadedTexture->GetSource().GetOwner(), LoadedTexture);
	EXPECT_EQ(LoadedTexture->GetSource().GetIdentity(), ImportedIdentity);

	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	std::filesystem::path Backup = Companions.front();
	Backup += ".durin-backup";
	std::filesystem::copy_file(Companions.front(), Backup,
		std::filesystem::copy_options::overwrite_existing);
	auto CorruptBytes = CompanionBytes;
	CorruptBytes.back() ^= std::byte{1};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		CorruptBytes, Companions.front()));
	LoadedTexture = nullptr;
	const auto Rejected =
		Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		LoadedTexture = Rejected;
	EXPECT_FALSE(Rejected);
	EXPECT_EQ(LoadedTexture, nullptr);
	EXPECT_TRUE(std::filesystem::exists(Backup));
	Durin::FByteBuffer AfterRejectedLoad;
	auto AfterRejectedLoadRead = Durin::FFileHelper::LoadFileToArray(Companions.front());
	ASSERT_TRUE(AfterRejectedLoadRead) << AfterRejectedLoadRead.error().GetMessage();
	AfterRejectedLoad = std::move(*AfterRejectedLoadRead);
	EXPECT_EQ(AfterRejectedLoad, CorruptBytes);
	ASSERT_TRUE(std::filesystem::remove(Backup));
	ASSERT_TRUE(std::filesystem::remove(Companions.front()));
	LoadedTexture = nullptr;
	const auto Missing =
		Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		LoadedTexture = Missing;
	EXPECT_FALSE(Missing);
	EXPECT_EQ(LoadedTexture, nullptr);
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		CompanionBytes, Companions.front()));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTexture2DTests, CompilationAppliesSerializedNormalizedProduct)
{
	InitializeDObjectSystem();
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "Texture2DCompilationDdc");
	const std::filesystem::path Source =
		Durin::Testing::GetTestWorkDirectory() / "Texture2DCompilation.png";
	WriteTextureFixture(Source);
	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Imported =
		Durin::AssetForge::Builtins::ImportTexture2DForTest(
			Source.generic_string(), "/TextureImportTests/SourceDomain");
	ASSERT_TRUE(Imported) << Imported.Message;

	Durin::FTextureSource SourceData;
	const Durin::FByteView TransparentPngData =
		std::as_bytes(std::span{TransparentPngBytes});
	{
		auto SourceDataResult = Durin::AssetForge::Builtins::TranslateTexture2DSource(TransparentPngData);
		ASSERT_TRUE(SourceDataResult);
		SourceData = std::move(*SourceDataResult);
	}
	std::optional<Durin::FTextureOperationResult> CompletionResult;
	int32 CompletionCount = 0;
	ASSERT_TRUE(Imported.Asset->BeginCachePlatformData({
		.Build = Durin::MakeTexture2DBuildRequest(SourceData, {.MaxResolution = 1}).value(),
		.ResultApplication = {.SourceReplacement = SourceData},
		.Priority = Durin::ETexture2DCompilationPriority::Interactive},
		[&](Durin::FTextureOperationResult Result) {
			++CompletionCount;
			CompletionResult = std::move(Result);
		}));
	EXPECT_TRUE(!Imported.Asset->IsAsyncCacheComplete());
	ASSERT_TRUE(Imported.Asset->FinishCachePlatformData(10.0));
	EXPECT_FALSE(!Imported.Asset->IsAsyncCacheComplete());
	ASSERT_TRUE(CompletionResult.has_value());
	EXPECT_EQ(CompletionCount, 1);
	EXPECT_EQ(CompletionResult->Status,
		Durin::ETextureCompilationStatus::Succeeded);
	EXPECT_EQ(Imported.Asset->GetMaxResolution(), 1u);
	ASSERT_NE(Imported.Asset->GetPlatformData(), nullptr);
	EXPECT_EQ(Imported.Asset->GetPlatformData()->Mips.front().Width, 1u);
}

TEST(FTexture2DTests, AsyncCompilationRetiresPreviousRequestBeforeReplacement)
{
	InitializeDObjectSystem();
	auto* Unpackaged = Durin::NewObject<Durin::DTexture2D>();
	const auto RejectedRebuild = Durin::AssetForge::Builtins::RebuildTexture2DFromSource(*Unpackaged, {});
	EXPECT_FALSE(RejectedRebuild);
	EXPECT_EQ(RejectedRebuild.error().Code, Durin::ETextureBuildOperationFailure::InvalidInput);
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "Texture2DCompletionDdc");
	const std::filesystem::path Source =
		Durin::Testing::GetTestWorkDirectory() / "Texture2DCompletion.png";
	WriteTextureFixture(Source);
	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Imported =
		Durin::AssetForge::Builtins::ImportTexture2DForTest(
			Source.generic_string(), "/TextureImportTests/CompletionContract");
	ASSERT_TRUE(Imported) << Imported.Message;

	const Durin::FByteView Encoded =
		std::as_bytes(std::span{TransparentPngBytes});
	auto MakeRequest = [&](Durin::FTextureSource SourceData) {
		return Durin::FTexture2DCompilationRequest{
			.Build = Durin::MakeTexture2DBuildRequest(SourceData, {.MaxResolution = 1}).value(),
			.ResultApplication = {.SourceReplacement = SourceData},
			.Priority = Durin::ETexture2DCompilationPriority::Interactive};
	};

	Durin::FTextureSource FailedSource;
	std::string Error;
	{
		auto FailedSourceResult = Durin::AssetForge::Builtins::TranslateTexture2DSource(Encoded);
		ASSERT_TRUE(FailedSourceResult);
		FailedSource = std::move(*FailedSourceResult);
	}
	auto FailedRequest = MakeRequest(std::move(FailedSource));
	FailedRequest.Build.Settings.Usage = static_cast<Durin::ETextureUsage>(255);
	std::optional<Durin::FTextureOperationResult> FailedResult;
	ASSERT_TRUE(Imported.Asset->BeginCachePlatformData(std::move(FailedRequest),
		[&](Durin::FTextureOperationResult Result) {
			FailedResult = std::move(Result);
		}));
	EXPECT_TRUE(Imported.Asset->FinishCachePlatformData(10.0)); // The failed request retains the prior usable product.
	ASSERT_TRUE(FailedResult.has_value());
	EXPECT_EQ(FailedResult->Status, Durin::ETextureCompilationStatus::Failed);
	EXPECT_EQ(FailedResult->Diagnostic, "Texture build failed.");

	Durin::FTextureSource FirstSource;
	Durin::FTextureSource SecondSource;
	{
		auto FirstSourceResult = Durin::AssetForge::Builtins::TranslateTexture2DSource(Encoded);
		ASSERT_TRUE(FirstSourceResult);
		FirstSource = std::move(*FirstSourceResult);
	}
	{
		auto SecondSourceResult = Durin::AssetForge::Builtins::TranslateTexture2DSource(Encoded);
		ASSERT_TRUE(SecondSourceResult);
		SecondSource = std::move(*SecondSourceResult);
	}
	std::optional<Durin::FTextureOperationResult> FirstResult;
	std::optional<Durin::FTextureOperationResult> SecondResult;
	int32 FirstCompletionCount = 0;
	ASSERT_TRUE(Imported.Asset->BeginCachePlatformData(MakeRequest(std::move(FirstSource)),
		[&](Durin::FTextureOperationResult Result) {
			++FirstCompletionCount;
			FirstResult = std::move(Result);
		}));
	ASSERT_TRUE(Imported.Asset->BeginCachePlatformData(MakeRequest(std::move(SecondSource)),
		[&](Durin::FTextureOperationResult Result) {
			SecondResult = std::move(Result);
		}));
	ASSERT_TRUE(FirstResult.has_value());
	EXPECT_EQ(FirstCompletionCount, 1);
	EXPECT_EQ(FirstResult->Status,
		Durin::ETextureCompilationStatus::Succeeded);
	EXPECT_TRUE(FirstResult->Diagnostic.empty());
	ASSERT_TRUE(Imported.Asset->FinishCachePlatformData(10.0));
	ASSERT_TRUE(SecondResult.has_value());
	EXPECT_EQ(SecondResult->Status,
		Durin::ETextureCompilationStatus::Succeeded);
	EXPECT_EQ(FirstCompletionCount, 1);
	EXPECT_TRUE(SecondResult->Diagnostic.empty());
	EXPECT_EQ(FailedResult->Diagnostic, "Texture build failed.");
}

TEST(FTexture2DTests, UsagePresetsChooseColorSpaceAndMipFilter)
{
	InitializeDObjectSystem();
	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "UsagePresetSource.png";
	WriteTextureFixture(Source);

	struct FExpectedPreset
	{
		Durin::ETextureUsage Usage;
		std::string_view AssetName;
		Durin::EPixelFormat PixelFormat;
		std::array<uint8, 4> ExpectedPixel;
	};
	const std::array Presets = {
		FExpectedPreset{Durin::ETextureUsage::Color, "PresetColor", Durin::EPixelFormat::BC3_UNORM_SRGB, {188, 0, 0, 128}},
		FExpectedPreset{Durin::ETextureUsage::Normal, "PresetNormal", Durin::EPixelFormat::BC5_UNORM, {128, 37, 0, 0}},
		FExpectedPreset{Durin::ETextureUsage::DataMask, "PresetDataMask", Durin::EPixelFormat::BC7_UNORM, {128, 0, 0, 128}}
	};

	for (const FExpectedPreset& Preset : Presets)
	{
		std::optional<Durin::UnifiedError::FError> LoadResultError;
		Durin::FTexture2DImportSettings Settings;
		Settings.Usage = Preset.Usage;
		const std::string AssetPathString = std::format("/TextureImportTests/{}", Preset.AssetName);
		Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(Source.generic_string(), AssetPathString, Settings);
		ASSERT_TRUE(Result) << Result.Message;
		ASSERT_NE(Result.Asset, nullptr);
		EXPECT_EQ(Result.Asset->GetUsage(), Preset.Usage);
		EXPECT_EQ(Result.Asset->IsSRGB(), Preset.Usage == Durin::ETextureUsage::Color);
		ASSERT_NE(Result.Asset->GetPlatformData(), nullptr);
		EXPECT_EQ(Result.Asset->GetPlatformData()->PixelFormat, Preset.PixelFormat);
		ASSERT_EQ(Result.Asset->GetPlatformData()->Mips.size(), 2u);
		ExpectPixelNear(DecodeFirstCompressedPixel(Preset.PixelFormat,
			Result.Asset->GetPlatformData()->Mips.back().Pixels), Preset.ExpectedPixel);

		Durin::FPackagePath AssetPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(AssetPathString, AssetPath));
		ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
		Durin::DTexture2D* Loaded = nullptr;
		const auto LoadResult =
			Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), nullptr, &LoadResultError);
			Loaded = LoadResult;
		ASSERT_TRUE(LoadResult) << (LoadResultError ? LoadResultError->ToString() : "");
		ASSERT_NE(Loaded, nullptr);
		EXPECT_EQ(Loaded->GetUsage(), Preset.Usage);
		ASSERT_TRUE(Loaded->FinishCachePlatformData());
		EXPECT_EQ(Loaded->GetPlatformData()->PixelFormat, Preset.PixelFormat);
		ExpectPixelNear(DecodeFirstCompressedPixel(Preset.PixelFormat,
			Loaded->GetPlatformData()->Mips.back().Pixels), Preset.ExpectedPixel);
		ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
		ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
	}
}

TEST(FTexture2DTests, BuildsCompleteNpotMipChainWithoutDroppingEdges)
{
	InitializeDObjectSystem();
	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "NpotTextureSource.tga";
	WriteNpotTextureFixture(Source);
	Durin::FTexture2DImportSettings Settings;
	Settings.Usage = Durin::ETextureUsage::DataMask;
	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(Source.generic_string(), "/TextureImportTests/Npot", Settings);
	ASSERT_TRUE(Result) << Result.Message;
	ASSERT_NE(Result.Asset, nullptr);
	const Durin::FTexturePlatformData* PlatformData = Result.Asset->GetPlatformData();
	ASSERT_NE(PlatformData, nullptr);
	EXPECT_EQ(PlatformData->PixelFormat, Durin::EPixelFormat::BC7_UNORM);
	ASSERT_EQ(PlatformData->Mips.size(), 3u);
	EXPECT_EQ(std::pair(PlatformData->Mips[0].Width, PlatformData->Mips[0].Height), std::pair(5u, 3u));
	EXPECT_EQ(std::pair(PlatformData->Mips[1].Width, PlatformData->Mips[1].Height), std::pair(2u, 1u));
	EXPECT_EQ(std::pair(PlatformData->Mips[2].Width, PlatformData->Mips[2].Height), std::pair(1u, 1u));
	ExpectPixelNear(DecodeFirstCompressedPixel(PlatformData->PixelFormat, PlatformData->Mips[2].Pixels),
		{43, 43, 43, 255});

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/Npot", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));

	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> ColorResult = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Source.generic_string(), "/TextureImportTests/NpotColor");
	ASSERT_TRUE(ColorResult) << ColorResult.Message;
	ASSERT_NE(ColorResult.Asset, nullptr);
	ASSERT_NE(ColorResult.Asset->GetPlatformData(), nullptr);
	EXPECT_EQ(ColorResult.Asset->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC1_UNORM_SRGB);
	EXPECT_TRUE(ColorResult.Asset->GetPlatformData()->IsValid());
	Durin::FPackagePath ColorAssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/NpotColor", ColorAssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(ColorAssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(ColorAssetPath));
}

TEST(FTexture2DTests, MaximumResolutionSelectsMipAlignedBaseLevel)
{
	InitializeDObjectSystem();
	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "LimitedTextureSource.tga";
	WriteNpotTextureFixture(Source);
	Durin::FTexture2DImportSettings Settings;
	Settings.MaxResolution = 4;
	Settings.CompressionQuality = Durin::ETextureCompressionQuality::Low;
	Settings.AlphaMipMode = Durin::ETextureAlphaMipMode::PreserveCoverage;
	Settings.AlphaCoverageThreshold = 0.4f;
	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Source.generic_string(), "/TextureImportTests/Limited", Settings);
	ASSERT_TRUE(Result) << Result.Message;
	ASSERT_NE(Result.Asset, nullptr);
	EXPECT_EQ(Result.Asset->GetMaxResolution(), 4u);
	EXPECT_EQ(Result.Asset->GetCompressionQuality(), Durin::ETextureCompressionQuality::Low);
	EXPECT_EQ(Result.Asset->GetAlphaMipMode(), Durin::ETextureAlphaMipMode::PreserveCoverage);
	EXPECT_FLOAT_EQ(Result.Asset->GetAlphaCoverageThreshold(), 0.4f);
	const Durin::FTexturePlatformData* PlatformData = Result.Asset->GetPlatformData();
	ASSERT_NE(PlatformData, nullptr);
	ASSERT_EQ(PlatformData->Mips.size(), 2u);
	EXPECT_EQ(std::pair(PlatformData->Mips[0].Width, PlatformData->Mips[0].Height), std::pair(2u, 1u));
	EXPECT_EQ(std::pair(PlatformData->Mips[1].Width, PlatformData->Mips[1].Height), std::pair(1u, 1u));

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/Limited", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Durin::DTexture2D* Loaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
		ASSERT_TRUE(Loaded->FinishCachePlatformData());
	}
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->GetMaxResolution(), 4u);
	EXPECT_EQ(Loaded->GetCompressionQuality(), Durin::ETextureCompressionQuality::Low);
	EXPECT_EQ(Loaded->GetAlphaMipMode(), Durin::ETextureAlphaMipMode::PreserveCoverage);
	EXPECT_FLOAT_EQ(Loaded->GetAlphaCoverageThreshold(), 0.4f);
	ASSERT_NE(Loaded->GetPlatformData(), nullptr);
	EXPECT_EQ(Loaded->GetPlatformData()->Mips.front().Width, 2u);
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTexture2DTests, PreservesMaskedAlphaCoverageWithoutChangingColor)
{
	Durin::FByteBuffer Pixels(8 * 8 * 4);
	constexpr std::array<uint8, 16> OpaqueCounts = {
		3, 3, 3, 3,
		3, 2, 2, 1,
		0, 0, 0, 0,
		0, 0, 0, 0
	};
	for (uint32 BlockY = 0; BlockY < 4; ++BlockY)
	{
		for (uint32 BlockX = 0; BlockX < 4; ++BlockX)
		{
			const uint8 OpaqueCount = OpaqueCounts[BlockY * 4 + BlockX];
			for (uint32 Pixel = 0; Pixel < 4; ++Pixel)
			{
				const uint32 X = BlockX * 2 + Pixel % 2;
				const uint32 Y = BlockY * 2 + Pixel / 2;
				const size_t Offset = (static_cast<size_t>(Y) * 8 + X) * 4;
				Pixels[Offset] = static_cast<std::byte>(X * 24);
				Pixels[Offset + 1] = static_cast<std::byte>(Y * 24);
				Pixels[Offset + 2] = std::byte{64};
				Pixels[Offset + 3] = Pixel < OpaqueCount
					? std::byte{255} : std::byte{0};
			}
		}
	}

	auto ImageResult24 = Durin::Image::FImage::TryCreate({.Width = 8, .Height = 8,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, std::move(Pixels));
	ASSERT_TRUE(ImageResult24);
	auto Source = std::move(*ImageResult24);
	Durin::FTexturePlatformData Average;
	Durin::FTexturePlatformData Preserved;
	auto AverageResult = Durin::BuildTexture2D({.SourceMips = std::span(&Source, 1),
		.Settings = {.CompressionQuality = Durin::ETextureCompressionQuality::High,
			.AlphaMipMode = Durin::ETextureAlphaMipMode::Average, .bSRGB = false}});
	ASSERT_TRUE(AverageResult);
	Average = std::move(*AverageResult);
	EXPECT_TRUE(AverageResult.has_value());
	auto PreservedResult = Durin::BuildTexture2D({.SourceMips = std::span(&Source, 1),
		.Settings = {.CompressionQuality = Durin::ETextureCompressionQuality::High,
			.AlphaMipMode = Durin::ETextureAlphaMipMode::PreserveCoverage, .bSRGB = false}});
	ASSERT_TRUE(PreservedResult);
	Preserved = std::move(*PreservedResult);
	ASSERT_GE(Average.Mips.size(), 2u);
	ASSERT_EQ(Preserved.Mips.size(), Average.Mips.size());

	const Durin::FByteBuffer AveragePixels = DecodeBC3Mip(Average.Mips[1]);
	const Durin::FByteBuffer PreservedPixels = DecodeBC3Mip(Preserved.Mips[1]);
	const double SourceCoverage = 20.0 / 64.0;
	const double AverageError = std::abs(CalculateDecodedCoverage(AveragePixels, 128) - SourceCoverage);
	const double PreservedError = std::abs(CalculateDecodedCoverage(PreservedPixels, 128) - SourceCoverage);
	EXPECT_LT(PreservedError, AverageError);
	for (size_t Offset = 0; Offset < AveragePixels.size(); Offset += 4)
	{
		EXPECT_EQ(PreservedPixels[Offset], AveragePixels[Offset]);
		EXPECT_EQ(PreservedPixels[Offset + 1], AveragePixels[Offset + 1]);
		EXPECT_EQ(PreservedPixels[Offset + 2], AveragePixels[Offset + 2]);
	}
}

TEST(FTexture2DTests, CompressedLayoutsCoverNpotAndTailMips)
{
	const Durin::FPixelFormatLayout BC1Npot = Durin::GetPixelFormatLayout(Durin::EPixelFormat::BC1_UNORM, 5, 3);
	EXPECT_EQ(BC1Npot.BlocksWide, 2u);
	EXPECT_EQ(BC1Npot.BlocksHigh, 1u);
	EXPECT_EQ(BC1Npot.RowPitch, 16u);
	EXPECT_EQ(BC1Npot.DataSize, 16u);

	const Durin::FPixelFormatLayout BC3Npot = Durin::GetPixelFormatLayout(Durin::EPixelFormat::BC3_UNORM, 5, 5);
	EXPECT_EQ(BC3Npot.BlocksWide, 2u);
	EXPECT_EQ(BC3Npot.BlocksHigh, 2u);
	EXPECT_EQ(BC3Npot.RowPitch, 32u);
	EXPECT_EQ(BC3Npot.DataSize, 64u);

	const Durin::FPixelFormatLayout BC7Tail = Durin::GetPixelFormatLayout(Durin::EPixelFormat::BC7_UNORM, 1, 1);
	EXPECT_EQ(BC7Tail.BlocksWide, 1u);
	EXPECT_EQ(BC7Tail.BlocksHigh, 1u);
	EXPECT_EQ(BC7Tail.RowPitch, 16u);
	EXPECT_EQ(BC7Tail.DataSize, 16u);

	Durin::FTexture2DMipData Mip;
	Mip.Width = 5;
	Mip.Height = 3;
	Mip.RowPitch = static_cast<uint32>(BC1Npot.RowPitch);
	Mip.Pixels = Durin::FSharedByteBuffer::Take(Durin::FByteBuffer(static_cast<size_t>(BC1Npot.DataSize)));
	EXPECT_TRUE(Mip.IsValid(Durin::EPixelFormat::BC1_UNORM));
	Mip.RowPitch = 8;
	EXPECT_FALSE(Mip.IsValid(Durin::EPixelFormat::BC1_UNORM));
}

TEST(FTexture2DTests, RecipeFailureReturnsDiagnosticWithoutProduct)
{
	InitializeDObjectSystem();
	FCacheLogCapture BuildLog("TextureCompressor");
	auto Source = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(16, std::byte{255}));
	ASSERT_TRUE(Source);
	const Durin::Image::FImage InvalidSource;
	const std::array<Durin::FTexture2DBuildInput, 4> Requests{{
		{.SourceMips = std::span(&*Source, 1), .Settings = {.Usage = static_cast<Durin::ETextureUsage>(255)}},
		{},
		{.SourceMips = std::span(&InvalidSource, 1)},
		{.SourceMips = std::span(&*Source, 1), .TargetPlatform = Durin::ECookTargetPlatform::Invalid},
	}};
	const std::array<std::string_view, 4> Reasons{
		"Texture2D build settings are invalid.", "Texture2D source mip chain is empty.",
		"Texture2D source mip chain is invalid.", "Texture2D build target is unsupported."};
	for (size_t Index = 0; Index < Requests.size(); ++Index)
	{
		BuildLog.Reset();
		const auto Built = Durin::BuildTexture2D(Requests[Index]);
		ASSERT_FALSE(Built);
		EXPECT_EQ(Built.error(), Reasons[Index]);
		EXPECT_TRUE(BuildLog.empty());
	}
	BuildLog.Reset();
	const auto Built = Durin::BuildTexture2D({.SourceMips = std::span(&*Source, 1)});
	ASSERT_TRUE(Built);
	EXPECT_TRUE(Built->IsValid());
	EXPECT_TRUE(BuildLog.empty());
}

TEST(FTexture2DTests, SharedSourceSlicesStayImmutableDuringWorkerBuild)
{
	InitializeDObjectSystem();
	using namespace Durin;
	// Nonzero offsets catch accidental reads from the backing allocation's start.
	FByteBuffer Bytes(11 + 9 * 7 * 4 + 4 * 3 * 4 + 13, std::byte{37});
	for (size_t Index = 11; Index < Bytes.size() - 13; ++Index)
		Bytes[Index] = static_cast<std::byte>((Index * 71) % 256);
	const auto Expected = Bytes;
	const auto Storage = FSharedByteBuffer::Take(std::move(Bytes));
	std::vector<Image::FImage> Images(2);
	auto ImageResult26 = Image::FImage::TryCreate({.Width = 9, .Height = 7,
		.Format = Image::ERawImageFormat::RGBA8}, Storage.MakeView(11, 9 * 7 * 4));
	ASSERT_TRUE(ImageResult26);
	Images[0] = std::move(*ImageResult26);
	auto ImageResult27 = Image::FImage::TryCreate({.Width = 4, .Height = 3,
		.Format = Image::ERawImageFormat::RGBA8}, Storage.MakeView(11 + 9 * 7 * 4, 4 * 3 * 4));
	ASSERT_TRUE(ImageResult27);
	Images[1] = std::move(*ImageResult27);
	FTexturePlatformData Generated, Supplied;
	bool Succeeded = false;
	auto Task = Tasks::Launch("Test.SharedTextureSource", [Images = std::move(Images), &Generated, &Supplied, &Succeeded] {
		auto GeneratedResult = BuildTexture2D({.SourceMips = std::span(Images.data(), 1),
			.Settings = {.AlphaMipMode = ETextureAlphaMipMode::PreserveCoverage, .bSRGB = false}});
		auto SuppliedResult = BuildTexture2D({.SourceMips = Images, .Settings = {.bSRGB = false}});
		Succeeded = GeneratedResult.has_value() && SuppliedResult.has_value();
		if (Succeeded)
		{
			Generated = std::move(*GeneratedResult);
			Supplied = std::move(*SuppliedResult);
		}
	});
	ASSERT_TRUE(Task.Wait());
	ASSERT_TRUE(Succeeded);
	EXPECT_EQ(Generated.Mips.size(), 4u);
	EXPECT_EQ(Supplied.Mips.size(), 2u);
	EXPECT_TRUE(std::ranges::equal(Storage.GetBytes(), Expected));
	EXPECT_TRUE(std::ranges::equal(Generated.Mips.front().Pixels, Supplied.Mips.front().Pixels));
}

TEST(FTexture2DTests, CancellationObservedInsideCompressionDiscardsTheMip)
{
	using namespace Durin;
	constexpr uint32 Size = 32;
	FByteBuffer Pixels(Size * Size * 4);
	auto Source = Image::FImage::TryCreate({.Width = Size, .Height = Size,
		.Format = Image::ERawImageFormat::RGBA8}, Pixels);
	ASSERT_TRUE(Source);
	const TextureMipBuilder::FBuildTextureMipsRequest Request{
		.SourceMips = std::span(&*Source, 1), .Settings = {.bSRGB = false}, .PixelFormat = EPixelFormat::BC1_UNORM};
	std::atomic<int> Checks = 0;
	// A single positive poll during the first mip must discard every partially encoded row.
	const TextureMipBuilder::FBuildExecutionOptions Options{.ShouldCancel = [&] { return ++Checks == 8; }};
	auto Result = TextureMipBuilder::BuildTextureMips(Request, &Options);
	ASSERT_FALSE(Result);
	EXPECT_EQ("Mip 0 compression failed: Texture build cancelled.", Result.error());
}

TEST(FTexture2DTests, ParallelCompressionMatchesSerialBytes)
{
	InitializeDObjectSystem();
	using namespace Durin;
	for (auto Quality : {ETextureCompressionQuality::Low, ETextureCompressionQuality::Normal,
		ETextureCompressionQuality::High})
	{
		// Normal quality crosses the encoder's 4096-block parallel batching threshold.
		// Low/high exercise the same block writers and NPOT tails with bounded inputs.
		const uint32 Width = Quality == ETextureCompressionQuality::Normal ? 257 : 9;
		const uint32 Height = Quality == ETextureCompressionQuality::Normal ? 259 : 11;
		SCOPED_TRACE(static_cast<int>(Quality));
		FByteBuffer Pixels(Width * Height * 4);
		uint32 Random = 12345;
		for (auto& Byte : Pixels)
		{
			Random = Random * 1664525u + 1013904223u;
			Byte = static_cast<std::byte>(Random >> 24);
		}
		auto ImageResult = Image::FImage::TryCreate({.Width = Width, .Height = Height,
			.Format = Image::ERawImageFormat::RGBA8}, Pixels);
		ASSERT_TRUE(ImageResult);
		auto Source = std::move(*ImageResult);
		for (auto Usage : {ETextureUsage::Color, ETextureUsage::Normal, ETextureUsage::DataMask})
		for (bool Transparent : {false, true})
		{
			if (Transparent && Usage != ETextureUsage::Color) continue;
			FTexturePlatformData Serial, Parallel;
			const TextureMipBuilder::FBuildExecutionOptions Control{.bParallelCompression = false};
			const TextureMipBuilder::FBuildTextureMipsRequest Request{
				.SourceMips = std::span(&Source, 1), .Settings = {.Usage = Usage, .CompressionQuality = Quality, .bSRGB = false},
				.PixelFormat = TextureMipBuilder::SelectPixelFormat(Durin::GetHostCookPlatform(), Usage, false, Transparent)};
			auto SerialResult = TextureMipBuilder::BuildTextureMips(Request, &Control);
			auto ParallelResult = TextureMipBuilder::BuildTextureMips(Request);
			ASSERT_TRUE(SerialResult);
			ASSERT_TRUE(ParallelResult);
			Serial = std::move(SerialResult->PlatformData);
			Parallel = std::move(ParallelResult->PlatformData);
			ASSERT_EQ(Serial.PixelFormat, Parallel.PixelFormat);
			ASSERT_EQ(Serial.Mips.size(), Parallel.Mips.size());
			for (size_t Index = 0; Index < Serial.Mips.size(); ++Index)
			{
				EXPECT_EQ(Serial.Mips[Index].Width, Parallel.Mips[Index].Width);
				EXPECT_EQ(Serial.Mips[Index].Height, Parallel.Mips[Index].Height);
				EXPECT_EQ(Serial.Mips[Index].RowPitch, Parallel.Mips[Index].RowPitch);
				EXPECT_TRUE(std::ranges::equal(Serial.Mips[Index].Pixels, Parallel.Mips[Index].Pixels));
			}
		}
	}
}

TEST(FTexture2DTests, PreservesLinearBuildSettingAndRebuildsColorSpace)
{
	InitializeDObjectSystem();
	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "LinearTextureSource.png";
	WriteTextureFixture(Source);
	Durin::FTexture2DImportSettings Settings;
	Settings.bSRGB = false;
	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(Source.generic_string(), "/TextureImportTests/Linear", Settings);
	ASSERT_TRUE(Result) << Result.Message;
	ASSERT_NE(Result.Asset, nullptr);
	EXPECT_FALSE(Result.Asset->IsSRGB());
	EXPECT_EQ(Result.Asset->GetUsage(), Durin::ETextureUsage::Color);
	ASSERT_NE(Result.Asset->GetPlatformData(), nullptr);
	EXPECT_EQ(Result.Asset->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC3_UNORM);

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/Linear", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	Durin::DTexture2D* Loaded = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
		ASSERT_TRUE(Loaded->FinishCachePlatformData());
	}
	ASSERT_NE(Loaded, nullptr);
	EXPECT_FALSE(Loaded->IsSRGB());
	EXPECT_EQ(Loaded->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC3_UNORM);
	ExpectPixelNear(DecodeFirstCompressedPixel(Loaded->GetPlatformData()->PixelFormat,
		Loaded->GetPlatformData()->Mips.back().Pixels), {128, 0, 0, 128});

	const Durin::FSharedByteBuffer LinearTail = Loaded->GetPlatformData()->Mips.back().Pixels;
	std::string Error;
	ASSERT_TRUE(Durin::AssetForge::Builtins::SetTexture2DSRGB(*Loaded, true));
	ASSERT_TRUE(Loaded->FinishCachePlatformData(10.0))
		<< Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Loaded).Diagnostic;
	EXPECT_TRUE(Loaded->IsSRGB());
	EXPECT_EQ(Loaded->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC3_UNORM_SRGB);
	EXPECT_FALSE(std::ranges::equal(Loaded->GetPlatformData()->Mips.back().Pixels, LinearTail));
	ExpectPixelNear(DecodeFirstCompressedPixel(Loaded->GetPlatformData()->PixelFormat,
		Loaded->GetPlatformData()->Mips.back().Pixels), {188, 0, 0, 128});
	ASSERT_TRUE(Durin::AssetForge::Builtins::SetTexture2DUsage(
		*Loaded, Durin::ETextureUsage::Normal));
	ASSERT_TRUE(Loaded->FinishCachePlatformData(10.0))
		<< Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Loaded).Diagnostic;
	EXPECT_EQ(Loaded->GetUsage(), Durin::ETextureUsage::Normal);
	EXPECT_FALSE(Loaded->IsSRGB());
	EXPECT_EQ(Loaded->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC5_UNORM);
	ExpectPixelNear(DecodeFirstCompressedPixel(Loaded->GetPlatformData()->PixelFormat,
		Loaded->GetPlatformData()->Mips.back().Pixels), {128, 37, 0, 0});
	ASSERT_TRUE(Durin::UnloadPackage(
		AssetPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTexture2DTests, ReflectedBuildSettingsRebuildTransactionallyAndSupportUndoRedo)
{
	InitializeDObjectSystem();
	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "TransactionalTextureSource.png";
	WriteTextureFixture(Source);
	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Source.generic_string(), "/TextureImportTests/Transactional");
	ASSERT_TRUE(Result) << Result.Message;
	Durin::DTexture2D* Texture = Result.Asset;
	ASSERT_NE(Texture, nullptr);
	Texture->SetFlags(Durin::EObjectFlags::Transactional);
	ASSERT_NE(Texture->GetPackage(), nullptr);
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());

	Durin::FProperty* UsageProperty = Texture->GetClass()->FindPropertyByName("Usage");
	Durin::FProperty* SRGBProperty = Texture->GetClass()->FindPropertyByName("bSRGB");
	Durin::FProperty* MaxResolutionProperty = Texture->GetClass()->FindPropertyByName("MaxResolution");
	Durin::FProperty* CompressionQualityProperty = Texture->GetClass()->FindPropertyByName("CompressionQuality");
	Durin::FProperty* AlphaMipModeProperty = Texture->GetClass()->FindPropertyByName("AlphaMipMode");
	Durin::FProperty* AlphaCoverageThresholdProperty = Texture->GetClass()->FindPropertyByName("AlphaCoverageThreshold");
	ASSERT_NE(UsageProperty, nullptr);
	ASSERT_NE(SRGBProperty, nullptr);
	ASSERT_NE(MaxResolutionProperty, nullptr);
	ASSERT_NE(CompressionQualityProperty, nullptr);
	ASSERT_NE(AlphaMipModeProperty, nullptr);
	ASSERT_NE(AlphaCoverageThresholdProperty, nullptr);
	Durin::FPropertyView PropertyView;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	std::string Error;
	const Durin::FPropertyViewContext Context{
		.ReportPropertyError = [&Error](std::string Message) { Error = std::move(Message); },
	};

	const auto SubmitUsage = [&](Durin::ETextureUsage Usage) {
		return PropertyView.SubmitPropertyValueEdit(Context,
			Durin::FPropertyEditTarget::ForMember(Texture, UsageProperty),
			[Usage](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
				static_cast<Durin::FEnumProperty*>(Property)->SetValueFromUInt64(
					Container, static_cast<uint64>(Usage), ArrayIndex);
			}, false);
	};
	const auto SubmitSRGB = [&](bool bSRGB) {
		return PropertyView.SubmitPropertyValueEdit(Context,
			Durin::FPropertyEditTarget::ForMember(Texture, SRGBProperty),
			[bSRGB](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
				*Property->ContainerPtrToValuePtr<bool>(Container, ArrayIndex) = bSRGB;
			}, false);
	};
	const auto SubmitMaxResolution = [&](uint32 MaxResolution) {
		return PropertyView.SubmitPropertyValueEdit(Context,
			Durin::FPropertyEditTarget::ForMember(Texture, MaxResolutionProperty),
			[MaxResolution](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
				*Property->ContainerPtrToValuePtr<uint32>(Container, ArrayIndex) = MaxResolution;
			}, false);
	};
	const auto SubmitCompressionQuality = [&](Durin::ETextureCompressionQuality Quality) {
		return PropertyView.SubmitPropertyValueEdit(Context,
			Durin::FPropertyEditTarget::ForMember(Texture, CompressionQualityProperty),
			[Quality](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
				static_cast<Durin::FEnumProperty*>(Property)->SetValueFromUInt64(
					Container, static_cast<uint64>(Quality), ArrayIndex);
			}, false);
	};
	const auto SubmitAlphaMipMode = [&](Durin::ETextureAlphaMipMode Mode) {
		return PropertyView.SubmitPropertyValueEdit(Context,
			Durin::FPropertyEditTarget::ForMember(Texture, AlphaMipModeProperty),
			[Mode](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
				static_cast<Durin::FEnumProperty*>(Property)->SetValueFromUInt64(
					Container, static_cast<uint64>(Mode), ArrayIndex);
			}, false);
	};
	const auto SubmitAlphaCoverageThreshold = [&](float Threshold) {
		return PropertyView.SubmitPropertyValueEdit(Context,
			Durin::FPropertyEditTarget::ForMember(Texture, AlphaCoverageThresholdProperty),
			[Threshold](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
				*Property->ContainerPtrToValuePtr<float>(Container, ArrayIndex) = Threshold;
			}, false);
	};

	const auto InitialPlatformDataIdentity = Texture->GetPlatformDataShared();
	ASSERT_TRUE(SubmitUsage(Durin::ETextureUsage::Normal)) << Error;
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::Normal);
	EXPECT_FALSE(Texture->IsSRGB());
	ASSERT_NE(Texture->GetPlatformData(), nullptr);
	EXPECT_EQ(Texture->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC5_UNORM);
	EXPECT_NE(Texture->GetPlatformDataShared(), InitialPlatformDataIdentity);
	EXPECT_TRUE(Texture->GetPackage()->IsDirty());

	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::Color);
	EXPECT_TRUE(Texture->IsSRGB());
	EXPECT_EQ(Texture->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC3_UNORM_SRGB);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::Normal);
	EXPECT_FALSE(Texture->IsSRGB());

	ASSERT_TRUE(SubmitSRGB(true)) << Error;
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_TRUE(Texture->IsSRGB());
	EXPECT_EQ(Texture->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC5_UNORM);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_FALSE(Texture->IsSRGB());
	EXPECT_EQ(Texture->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC5_UNORM);

	ASSERT_TRUE(SubmitMaxResolution(1)) << Error;
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetMaxResolution(), 1u);
	ASSERT_EQ(Texture->GetPlatformData()->Mips.size(), 1u);
	EXPECT_EQ(Texture->GetPlatformData()->Mips.front().Width, 1u);
	ASSERT_TRUE(SubmitCompressionQuality(Durin::ETextureCompressionQuality::High)) << Error;
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetCompressionQuality(), Durin::ETextureCompressionQuality::High);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetCompressionQuality(), Durin::ETextureCompressionQuality::Normal);
	EXPECT_EQ(Texture->GetMaxResolution(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetMaxResolution(), 0u);
	EXPECT_EQ(Texture->GetPlatformData()->Mips.front().Width, 2u);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetMaxResolution(), 1u);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetCompressionQuality(), Durin::ETextureCompressionQuality::High);
	ASSERT_TRUE(SubmitAlphaMipMode(Durin::ETextureAlphaMipMode::PreserveCoverage)) << Error;
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetAlphaMipMode(), Durin::ETextureAlphaMipMode::PreserveCoverage);
	ASSERT_TRUE(SubmitAlphaCoverageThreshold(0.4f)) << Error;
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.4f);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.5f);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetAlphaMipMode(), Durin::ETextureAlphaMipMode::Average);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetAlphaMipMode(), Durin::ETextureAlphaMipMode::PreserveCoverage);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.4f);

	Error.clear();
	ASSERT_TRUE(SubmitUsage(static_cast<Durin::ETextureUsage>(255))) << Error;
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::Color);
	EXPECT_TRUE(Texture->IsSRGB());
	ASSERT_TRUE(SubmitCompressionQuality(static_cast<Durin::ETextureCompressionQuality>(255))) << Error;
	EXPECT_EQ(Texture->GetCompressionQuality(), Durin::ETextureCompressionQuality::Normal);
	ASSERT_TRUE(SubmitAlphaMipMode(static_cast<Durin::ETextureAlphaMipMode>(255))) << Error;
	EXPECT_EQ(Texture->GetAlphaMipMode(), Durin::ETextureAlphaMipMode::Average);
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	const auto LastBuild = [&] { return Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId; };
	const auto BeforeGesture = LastBuild();
	Durin::PropertyEditor::FPropertyControl Gesture;
	ASSERT_TRUE(Gesture.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Texture, AlphaCoverageThresholdProperty)), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Gesture, 1.0f));
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.5f);
	Durin::FPropertyValueSnapshot Corrected;
	ASSERT_TRUE(Durin::CapturePropertyValue(AlphaCoverageThresholdProperty, Texture, 0, Corrected));
	EXPECT_TRUE(Durin::Testing::ApplyControlInput(Gesture, Corrected));
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.5f);
	EXPECT_EQ(LastBuild(), BeforeGesture);
	ASSERT_TRUE(Gesture.Finish(false));
	EXPECT_NE(LastBuild(), BeforeGesture);
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.5f);
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC3_UNORM_SRGB);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.4f);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FLOAT_EQ(Texture->GetAlphaCoverageThreshold(), 0.5f);
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));

	Transactions->Reset();
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/Transactional", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(
		AssetPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTexture2DTests, BuildSettingEditsCommitAndCancelThePreviousBuildBeforeEditing)
{
	InitializeDObjectSystem();
	const std::filesystem::path Source =
		Durin::Testing::GetTestWorkDirectory() / "AsyncTransactionalTextureSource.png";
	WriteTextureFixture(Source);
	const Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Imported = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Source.generic_string(), "/TextureImportTests/AsyncTransactional");
	ASSERT_TRUE(Imported) << Imported.Message;
	Durin::DTexture2D* Texture = Imported.Asset;
	ASSERT_NE(Texture, nullptr);
	Durin::FProperty* UsageProperty = Texture->GetClass()->FindPropertyByName("Usage");
	ASSERT_NE(UsageProperty, nullptr);
	Durin::FPropertyView PropertyView;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	std::string Error;
	const Durin::FPropertyViewContext Context{
		.ReportPropertyError = [&Error](std::string Message) { Error = std::move(Message); }};
	const auto SubmitUsage = [&](Durin::ETextureUsage Usage) {
		return PropertyView.SubmitPropertyValueEdit(
			Context,
			Durin::FPropertyEditTarget::ForMember(Texture, UsageProperty),
			[Usage](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
				static_cast<Durin::FEnumProperty*>(Property)->SetValueFromUInt64(
					Container, static_cast<uint64>(Usage), ArrayIndex);
			},
			false);
	};
	ASSERT_TRUE(EnsureTextureCompilingManager());
	const auto Preview = Texture->GetPlatformDataShared();
	ASSERT_TRUE(Preview);
	std::mutex Mutex;
	std::condition_variable Condition;
	bool bEntered = false;
	bool bRelease = false;
	struct FWorkerRelease
	{
		std::mutex& Mutex;
		std::condition_variable& Condition;
		bool& Released;
		~FWorkerRelease()
		{
			{ std::lock_guard Lock(Mutex); Released = true; }
			Condition.notify_all();
			Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		}
	} WorkerRelease{Mutex, Condition, bRelease};
	Durin::AssetPrivate::SetTexture2DCompilationPhaseHookForTests(
		[&](uint64, Durin::ETexture2DCompilationPhase Phase) {
			if (Phase != Durin::ETexture2DCompilationPhase::Building) return;
			std::unique_lock Lock(Mutex);
			if (bEntered) return;
			bEntered = true;
			Condition.notify_all();
			Condition.wait_for(Lock, std::chrono::seconds(10), [&] { return bRelease; });
		});

	ASSERT_TRUE(SubmitUsage(Durin::ETextureUsage::Normal)) << Error;
	{
		std::unique_lock Lock(Mutex);
		ASSERT_TRUE(Condition.wait_for(Lock, std::chrono::seconds(10), [&] { return bEntered; }));
	}
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::Normal);
	EXPECT_FALSE(Texture->IsSRGB());
	EXPECT_TRUE(Transactions->CanUndo());
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_EQ(Texture->GetPlatformDataShared(), Preview);
	EXPECT_FALSE(Texture->HasPlatformData());

	{
		std::lock_guard Lock(Mutex);
		bRelease = true;
		Condition.notify_all();
	}
	ASSERT_TRUE(SubmitUsage(Durin::ETextureUsage::DataMask)) << Error;
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::DataMask);
	EXPECT_FALSE(Texture->IsAsyncCacheComplete());
	EXPECT_EQ(Texture->GetPlatformDataShared(), Preview);
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Texture->HasPlatformData());
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::DataMask);
	EXPECT_NE(Texture->GetPlatformDataShared(), Preview);

	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::Normal);
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC5_UNORM);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::Color);
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetPlatformData()->PixelFormat, Durin::EPixelFormat::BC3_UNORM_SRGB);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Texture->GetUsage(), Durin::ETextureUsage::DataMask);

	Transactions->Reset();
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureImportTests/AsyncTransactional", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(
		AssetPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTexture2DTests, FailedSettingsBuildRetainsEditAndDoesNotSupplySaveOrCookPayload)
{
	using namespace Durin;
	InitializeDObjectSystem();
	const auto Root = Testing::GetTestWorkDirectory() / "FailedTextureSettingsBuild";
	FScopedDerivedDataCacheRoot CacheRoot(Root / "DDC");
	std::filesystem::create_directories(Root);
	const auto SourcePath = Root / "Source.png";
	WriteTextureFixture(SourcePath);
	const auto Imported = AssetForge::Builtins::ImportTexture2DForTest(
		SourcePath.generic_string(), "/TextureImportTests/FailedSettingsBuild");
	ASSERT_TRUE(Imported) << Imported.Message;
	auto& Texture = *Imported.Asset;
	const auto Preview = Texture.GetPlatformDataShared();
	ASSERT_TRUE(Preview);
	ASSERT_EQ(Preview->Mips.front().Width, 2u);
	Texture.GetSource().ReleaseSourceMemory();
	auto& Bulk = const_cast<FEditorBulkData&>(Texture.GetSource().GetBulkData());
	const auto SourceBytes = Bulk.GetPayload().GetResult();
	ASSERT_TRUE(SourceBytes);
	FByteBuffer Damaged(SourceBytes->GetBytes().begin(), SourceBytes->GetBytes().end());
	ASSERT_FALSE(Damaged.empty());
	Damaged[0] ^= std::byte{1};
	ASSERT_TRUE(Bulk.UpdatePayload(Damaged));
	ASSERT_TRUE(Texture.GetSource().IsValid());
	ASSERT_FALSE(Texture.GetSource().GetMipData().IsValid());

	Tests::FTestEditorTransactorOwner Transactions;
	FPropertyView View;
	const FPropertyViewContext Context{.ReportPropertyError = [](std::string Error) { ADD_FAILURE() << Error; }};
	auto* Resolution = Texture.GetClass()->FindPropertyByName("MaxResolution");
	ASSERT_NE(Resolution, nullptr);
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, FPropertyEditTarget::ForMember(&Texture, Resolution),
		[](FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<uint32>(Container, Index) = 1;
		}, false));
	EXPECT_EQ(Texture.GetMaxResolution(), 1u);
	EXPECT_TRUE(Transactions->CanUndo());
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_FALSE(Texture.FinishCachePlatformData(10.0));
	EXPECT_EQ(AssetPrivate::GetTexture2DCompilationDiagnosticForTests(Texture).Phase, ETexture2DCompilationPhase::Failed);
	EXPECT_EQ(Texture.GetMaxResolution(), 1u);
	EXPECT_EQ(Texture.GetPlatformDataShared(), Preview);
	EXPECT_FALSE(Texture.HasPlatformData());
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);

	// Even with valid preview pixels installed, Cook fails if it cannot build current inputs.
	FCookContext RejectedCook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	EXPECT_FALSE(RejectedCook.AddPackage("/Game/CookedTexture", Texture.GetPackage()));
	EXPECT_TRUE(RejectedCook.GetSavePlans().empty());

	// Repair the source without regenerating the live preview.
	ASSERT_TRUE(Bulk.UpdatePayload(SourceBytes->GetBytes()));
	Texture.GetSource().ReleaseSourceMemory();
	ASSERT_TRUE(SavePackage(Texture.GetPackage()));
	const FPackageCatalogEntry Entry = FindPackageExact(Texture.GetPackage()->GetPackagePathIdentity());
	ASSERT_TRUE(Entry);
	FAssetPackageInspection Authored;
	ASSERT_TRUE(InspectAssetPackage(Entry->PhysicalPath, Authored));
	const auto* SavedResolution = Authored.FindField("MaxResolution");
	ASSERT_NE(SavedResolution, nullptr);
	uint32 ActualResolution = 0;
	ASSERT_TRUE(SavedResolution->TryReadScalar(ActualResolution));
	EXPECT_EQ(ActualResolution, 1u);
	EXPECT_EQ(Authored.FindField("PlatformData"), nullptr);

	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage("/Game/CookedTexture", Texture.GetPackage()));
	ASSERT_TRUE(PublishCookContext(Cook, Root / "Cook"));
	FAssetPackageInspection Cooked;
	FPackagePath CookedPath;
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/CookedTexture", CookedPath));
	const auto Inspected = InspectAssetPackage((Root / "Cook/Game/CookedTexture.dasset").generic_string(), CookedPath, Cooked);
	ASSERT_TRUE(Inspected) << Inspected.error().ToString();
	const auto* CookedPlatform = Cooked.FindField("PlatformData");
	ASSERT_NE(CookedPlatform, nullptr);
	FPackageBulkStorageDescriptor Descriptor;
	ASSERT_TRUE(CookedPlatform->TryReadBulkDataStorageDescriptor(Descriptor));
	auto Request = Texture.CreateBuildRequest({.MaxResolution = 1, .bSRGB = true});
	ASSERT_TRUE(Request);
	Request->TargetPlatform = ECookTargetPlatform::Win64;
	auto Expected = BuildTexture2DDetached(*Request);
	ASSERT_TRUE(Expected);
	ASSERT_EQ(Expected->Mips.front().Width, 1u);
	FByteBuffer ExpectedBytes;
	FCanonicalMemoryWriter Writer(ExpectedBytes, EArchivePurpose::CookedPayload, {.Target = {"Win64", "Game"}});
	Expected->Serialize(Writer);
	ASSERT_FALSE(Writer.IsError());
	EXPECT_EQ(Descriptor.ContentHash, FXxHash128::HashBuffer(ExpectedBytes));
	EXPECT_EQ(Texture.GetPlatformDataShared(), Preview);
	EXPECT_FALSE(Texture.HasPlatformData());

	Transactions->Reset();
	const auto PackagePath = Texture.GetPackage()->GetPackagePathIdentity();
	ASSERT_TRUE(UnloadPackage(PackagePath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(PackagePath));
}

TEST(FVolumeTextureTests, ArchiveBoundsReplacementAndSaveImmutability)
{
	using namespace Durin;
	FVolumeTexturePlatformData Source;
	Source.PixelFormat = EPixelFormat::R8_UNORM;
	auto& Mip = Source.Mips.emplace_back();
	Mip.Width = Mip.Height = Mip.Depth = Mip.RowPitch = Mip.DepthPitch = 1;
	Mip.Voxels = FSharedByteBuffer::Take(FByteBuffer{std::byte{42}});
	ASSERT_TRUE(Source.IsValid());
	const FArchiveState Context{.Target = {"Win64", "Game"}};
	FByteBuffer Bytes;
	FCanonicalMemoryWriter Writer(Bytes, EArchivePurpose::DerivedDataPayload, Context);
	Source.Serialize(Writer);
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	FCountingArchive Counter(EArchivePurpose::DerivedDataPayload, Context);
	Source.Serialize(Counter);
	EXPECT_FALSE(Counter.IsError());
	EXPECT_EQ(Counter.Tell(), Bytes.size());
	FHashingArchive Hasher(EArchivePurpose::DerivedDataPayload, Context);
	Source.Serialize(Hasher);
	EXPECT_FALSE(Hasher.IsError());
	EXPECT_EQ(Hasher.Finalize(), FXxHash128::HashBuffer(Bytes));
	EXPECT_EQ(Source.Mips.size(), 1u);
	EXPECT_TRUE(std::ranges::equal(Source.Mips.front().Voxels, FByteBuffer{std::byte{42}}));

	FByteBuffer Adjacent = Bytes;
	Adjacent.insert(Adjacent.end(), Bytes.begin(), Bytes.end());
	FCanonicalMemoryReader Parent(Adjacent);
	FByteView Region;
	ASSERT_TRUE(Parent.ReadRegion(Bytes.size(), Region));
	EXPECT_EQ(Region.data(), Adjacent.data());
	FCanonicalMemoryReader First(Region, EArchivePurpose::DerivedDataPayload, Context);
	FVolumeTexturePlatformData Loaded = Source;
	Loaded.Mips.push_back(Source.Mips.front());
	Loaded.Serialize(First);
	ASSERT_FALSE(First.IsError()) << First.GetError();
	EXPECT_TRUE(RequireArchiveEnd(First));
	EXPECT_EQ(Loaded.Mips.size(), 1u);
	EXPECT_EQ(Parent.GetRemainingPayloadBytes(), Bytes.size());

	for (size_t Size = 0; Size < Bytes.size(); ++Size)
	{
		FCanonicalMemoryReader Truncated(FByteView(Bytes).first(Size),
			EArchivePurpose::DerivedDataPayload, Context);
		FVolumeTexturePlatformData Discarded;
		Discarded.Serialize(Truncated);
		EXPECT_TRUE(Truncated.IsError()) << Size;
	}
	FCanonicalMemoryReader Trailing(Adjacent, EArchivePurpose::DerivedDataPayload, Context);
	Loaded.Serialize(Trailing);
	ASSERT_FALSE(Trailing.IsError());
	EXPECT_FALSE(RequireArchiveEnd(Trailing));
	EXPECT_EQ(Trailing.GetFailure()->Code, EArchiveFailureCode::TrailingData);

	auto Oversized = Bytes;
	const uint64 Size = MaximumTexturePayloadBytes + 1;
	for (uint32 Index = 0; Index < 8; ++Index)
		Oversized[52 + Index] = static_cast<std::byte>(Size >> (Index * 8));
	FCanonicalMemoryReader OversizedReader(Oversized, EArchivePurpose::DerivedDataPayload, Context);
	FVolumeTexturePlatformData Discarded;
	Discarded.Serialize(OversizedReader);
	ASSERT_TRUE(OversizedReader.IsError());
	EXPECT_EQ(OversizedReader.GetFailure()->Code, EArchiveFailureCode::LimitExceeded);
	EXPECT_TRUE(Discarded.Mips.empty());
	EXPECT_EQ(OversizedReader.Tell(), TexturePayloadHeaderSize);

	FArchiveState Unsupported{.Target = {"Other", "Game"}};
	FCanonicalMemoryReader UnsupportedReader(Bytes, EArchivePurpose::DerivedDataPayload, Unsupported);
	Discarded.Serialize(UnsupportedReader);
	ASSERT_TRUE(UnsupportedReader.IsError());
	EXPECT_EQ(UnsupportedReader.GetFailure()->Code, EArchiveFailureCode::UnsupportedTarget);
	EXPECT_EQ(UnsupportedReader.Tell(), 0u);
}

TEST(FVolumeTextureTests, RawArchiveWithoutBorrowingFailsExplicitly)
{
	using namespace Durin;
	// Supplies exact raw transfer but cannot lend the backing byte owner.
	class FRawReader final : public FArchive
	{
	public:
		explicit FRawReader(FByteView Bytes)
			: FArchive({.Direction = EArchiveDirection::Load,
				.Capabilities = EArchiveCapability::RawBytes,
				.Target = {"Win64", "Game"}}), Reader(Bytes) {}
		auto SerializeRawBytes(FMutableByteView Bytes) -> void override
		{
			Reader.ReadBytes(Bytes);
			if (Reader.IsError()) Fail(Reader.GetFailure()->Code, Reader.GetError());
		}
		FCanonicalMemoryReader Reader;
	};
	FVolumeTexturePlatformData Source;
	Source.PixelFormat = EPixelFormat::R8_UNORM;
	auto& Mip = Source.Mips.emplace_back();
	Mip.Width = Mip.Height = Mip.Depth = Mip.RowPitch = Mip.DepthPitch = 1;
	Mip.Voxels = FSharedByteBuffer::Take(FByteBuffer{std::byte{42}});
	FByteBuffer Bytes;
	const FArchiveState Context{.Target = {"Win64", "Game"}};
	FCanonicalMemoryWriter Writer(Bytes, EArchivePurpose::DerivedDataPayload, Context);
	Source.Serialize(Writer);
	ASSERT_FALSE(Writer.IsError());
	FRawReader Reader(Bytes);
	FVolumeTexturePlatformData Discarded;
	Discarded.Serialize(Reader);
	ASSERT_TRUE(Reader.IsError());
	EXPECT_EQ(Reader.GetFailure()->Code, EArchiveFailureCode::UnsupportedCapability);
	EXPECT_EQ(Reader.Reader.Tell(), TexturePayloadHeaderSize);
	EXPECT_TRUE(Discarded.Mips.empty());
}

TEST(FTexture2DTests, TranslationReturnsOwnedSourceAndRetainsDecodeCause)
{
	Durin::FTextureSource Source;
	using namespace Durin::AssetForge::Builtins;
	{
		auto SourceResult = TranslateTexture2DSource(std::as_bytes(std::span{TransparentPngBytes}));
		ASSERT_TRUE(SourceResult);
		Source = std::move(*SourceResult);
	}
	ASSERT_TRUE(Source.IsValid());
	const auto Empty = TranslateTexture2DSource({});
	ASSERT_FALSE(Empty);
	EXPECT_TRUE(Source.IsValid());
	EXPECT_EQ(Empty.error(), Durin::Image::ToString(Durin::Image::FImageDecodeError{.Code = Durin::Image::EImageDecodeError::Empty}));
	const std::array<std::byte, 3> Bytes{std::byte{1}, std::byte{2}, std::byte{3}};
	const auto Corrupt = TranslateTexture2DSource(Bytes);
	ASSERT_FALSE(Corrupt);
	EXPECT_NE(Corrupt.error(), Empty.error());
}

TEST(FTexture2DTests, PropertySettersRetainInvalidSettingsAndCompilationCauses)
{
	InitializeDObjectSystem();
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	auto* Texture = NewObject<DTexture2D>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient);
	const auto OriginalUsage = Texture->GetUsage();
	const auto OriginalQuality = Texture->GetCompressionQuality();
	const auto OriginalMode = Texture->GetAlphaMipMode();
	const auto OriginalThreshold = Texture->GetAlphaCoverageThreshold();
	const auto Usage = SetTexture2DUsage(*Texture, static_cast<ETextureUsage>(255));
	const auto Quality = SetTexture2DCompressionQuality(*Texture, static_cast<ETextureCompressionQuality>(255));
	const auto Mode = SetTexture2DAlphaMipMode(*Texture, static_cast<ETextureAlphaMipMode>(255));
	const auto Threshold = SetTexture2DAlphaCoverageThreshold(*Texture, -1.0f);
	for (const auto* Result : {&Usage, &Quality, &Mode, &Threshold})
	{
		EXPECT_FALSE(*Result);
		EXPECT_EQ(Result->error().Code, ETextureBuildOperationFailure::InvalidInput);
		EXPECT_FALSE(Result->error().InputReason.empty());
	}
	EXPECT_EQ(Texture->GetUsage(), OriginalUsage);
	EXPECT_EQ(Texture->GetCompressionQuality(), OriginalQuality);
	EXPECT_EQ(Texture->GetAlphaMipMode(), OriginalMode);
	EXPECT_EQ(Texture->GetAlphaCoverageThreshold(), OriginalThreshold);
	EXPECT_TRUE(SetTexture2DSRGB(*Texture, Texture->IsSRGB()));
	const auto MissingPackage = SetTexture2DSRGB(*Texture, !Texture->IsSRGB());
	EXPECT_FALSE(MissingPackage);
	EXPECT_EQ(MissingPackage.error().Code, ETextureBuildOperationFailure::InvalidInput);
}

TEST(FTextureSourceTests, ShippedTextureAndMeshSourcesRoundTripThroughSavedPackages)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins");
	FScopedOfflinePreparation Offline;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Scratch = Testing::GetTestWorkDirectory() / "SourceEncoding";
	const auto EngineDir = std::filesystem::path(FPaths::EngineDir());
	for (const auto& [Name, Content] : {std::pair{"Engine", EngineDir / "Content"},
		std::pair{"Game", EngineDir / "../Sandbox/Content"}})
	{
		const auto Target = Scratch / Name;
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(Content))
		{
			const auto& File = Entry.path();
			if (File.extension() != ".dasset" && File.extension() != ".dbulk") continue;
			const auto Copy = Target / File.lexically_relative(Content);
			std::filesystem::create_directories(Copy.parent_path());
			std::filesystem::copy_file(File, Copy, std::filesystem::copy_options::overwrite_existing);
		}
		Testing::RegisterMountPointForTests(std::format("/{}/", Name), Target.generic_string() + "/");
	}
	ASSERT_TRUE(RefreshAssetRegistry());
	for (const char* Name : {"Engine/Models/Box", "Engine/Models/Sphere", "Engine/Models/SplineBox",
		"Game/Models/GrayboxPawn", "Engine/Renderer/DefaultSkyCube", "Engine/Renderer/DefaultStudioCube",
		"Engine/Renderer/ThumbnailStudioCube", "Game/Textures/TEX_StoneHead",
		"Game/Volumes/VolumetricCloud/VT_Cloud_Base_Voronoi_128", "Game/Volumes/VolumetricCloud/VT_Cloud_Detail_Voronoi_64",
		"Game/Materials/Metal/Metal053C_1K-JPG_Color", "Game/Materials/Metal/Metal053C_1K-JPG_Metalness",
		"Game/Materials/Metal/Metal053C_1K-JPG_NormalDX", "Game/Materials/Metal/Metal053C_1K-JPG_Roughness"})
	{
		SCOPED_TRACE(Name);
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::string("/") + Name, Path));
		const auto PackageBytes = [&] {
			auto File = Scratch / Name;
			const auto Main = std::filesystem::file_size(File.replace_extension(".dasset"));
			File.replace_extension(".dbulk");
			return Main + (std::filesystem::exists(File) ? std::filesystem::file_size(File) : 0);
		};
		const auto Before = PackageBytes();
		ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
		std::optional<UnifiedError::FError> Error;
		auto* Package = LoadPackage(Path, nullptr, &Error);
		ASSERT_TRUE(Package) << (Error ? Error->ToString() : Name);
		ASSERT_EQ(Package->GetTopLevelAssets().size(), 1u);
		auto* Asset = Package->GetTopLevelAssets().front();
		FSharedByteBuffer Canonical;
		FXxHash128 Identity;
		if (auto* Texture = Cast<DTexture>(Asset))
		{
			auto Source = Texture->GetSource().CopyTornOff();
			Canonical = Source.GetMipData().GetData();
			Identity = Source.GetIdentity();
			ASSERT_TRUE(Source.Recompress());
			ASSERT_TRUE(Texture->ReplaceSourceStorage(std::move(Source)));
		}
		else
		{
			auto* Mesh = Cast<DStaticMesh>(Asset);
			ASSERT_NE(Mesh, nullptr);
			auto& Source = const_cast<FStaticMeshSource&>(Mesh->GetSource());
			const auto Original = Source.ReadCanonicalGeometry();
			ASSERT_TRUE(Original);
			Canonical = *Original;
			Identity = Source.GetIdentity();
			const auto LODs = Source.AcquireLODs();
			ASSERT_TRUE(LODs);
			std::vector<FMeshDescription> Values;
			for (const auto& LOD : *LODs) Values.push_back(*LOD);
			ASSERT_TRUE(Source.InitializeLODs(std::move(Values)));
		}
		ASSERT_FALSE(Canonical.IsEmpty());
		ASSERT_TRUE(SavePackage(Package));
		ASSERT_TRUE(UnloadPackage(Path));
		Package = LoadPackage(Path, nullptr, &Error);
		ASSERT_TRUE(Package) << (Error ? Error->ToString() : Name);
		Asset = Package->GetTopLevelAssets().front();
		FSharedByteBuffer Reloaded;
		if (auto* Texture = Cast<DTexture>(Asset))
		{
			EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
			Reloaded = Texture->GetSource().GetMipData().GetData();
		}
		else
		{
			const auto& Source = Cast<DStaticMesh>(Asset)->GetSource();
			EXPECT_EQ(Source.GetIdentity(), Identity);
			const auto Bytes = Source.ReadCanonicalGeometry();
			ASSERT_TRUE(Bytes);
			Reloaded = *Bytes;
		}
		ASSERT_TRUE(std::ranges::equal(Canonical.GetBytes(), Reloaded.GetBytes()));
		EXPECT_LE(PackageBytes(), Before);
		std::cout << "source_roundtrip " << Name << " canonical=" << Canonical.GetSize()
			<< " before=" << Before << " after=" << PackageBytes() << std::endl;
		ASSERT_TRUE(UnloadPackage(Path));
	}
}
