#include "RHIResources.h"
#include "Image/ImageLayout.h"
#include "PixelFormat.h"
#include "Backend/RHITextureUpload.h"
#include "Backend/RHIValidation.h"

#include <gtest/gtest.h>

namespace Durin
{
	TEST(FRHITransferValidationTests, EveryFormatUsesTightCoreGeometry)
	{
		for (uint32 Index = 1; Index < static_cast<uint32>(EPixelFormat::Count); ++Index)
		{
			const auto Format = static_cast<EPixelFormat>(Index);
			const auto& Info = GetPixelFormatInfo(Format);
			SCOPED_TRACE(Info.Name);
			ASSERT_GT(Info.BlockSize, 0u);
			for (auto Extent : {Image::FImageExtent{1, 1}, Image::FImageExtent{3, 5},
				Image::FImageExtent{7, 9}, Image::FImageExtent{1, 16384}, Image::FImageExtent{0, 1},
				Image::FImageExtent{UINT32_MAX, UINT32_MAX}})
			{
				const auto Expected = Image::GetTightImageLayout({Info.BlockSize, Info.BytesPerBlock}, Extent);
				const auto Actual = GetPixelFormatLayout(Format, Extent.Width, Extent.Height);
				EXPECT_EQ(Actual.BlocksWide, Expected.BlocksWide);
				EXPECT_EQ(Actual.BlocksHigh, Expected.BlocksHigh);
				EXPECT_EQ(Actual.RowPitch, Expected.RowPitch);
				EXPECT_EQ(Actual.DataSize, Expected.TotalBytes);
			}
		}
		EXPECT_EQ(GetPixelFormatLayout(EPixelFormat::BC1_UNORM, 7, 5).DataSize, 32u);
		EXPECT_EQ(GetPixelFormatLayout(EPixelFormat::BC7_UNORM, 7, 5).DataSize, 64u);
		EXPECT_EQ(GetPixelFormatLayout(EPixelFormat::Unknown, 1, 1).DataSize, 0u);
	}

	TEST(FRHITransferValidationTests, UploadSeparatesSourcePaddingFromPackedVolume)
	{
		const auto Packed = ComputeTextureUploadLayout(EPixelFormat::BC1_UNORM,
			{0, 0, 0, 0, 0, 0, 7, 5, 3}, 24, 64, 168);
		ASSERT_TRUE(Packed);
		EXPECT_EQ(Packed->RequiredSourceBytes, 168u);
		EXPECT_EQ(Packed->RowPitch, 16u);
		EXPECT_EQ(Packed->DepthPitch, 32u);
		EXPECT_EQ(Packed->Size, 96u);
		const auto Overflow = ComputeTextureUploadLayout(EPixelFormat::R8_UNORM,
			{0, 0, 0, 0, 0, 0, 65536, 32768, 2}, 65536, 1u << 31, SIZE_MAX);
		ASSERT_FALSE(Overflow);
		EXPECT_EQ(Overflow.error(), ERHITextureUploadDataError::FootprintOverflow);
	}

	TEST(FRHITransferValidationTests, FootprintResultDoesNotRetainPreviousFailure)
	{
		FRHITexture Texture(FRHITextureCreateDesc::Create2D("Footprint", 8, 8, EPixelFormat::RGBA8_UNORM));
		FRHIBufferTextureCopyRegion Region{.BufferOffset = 1, .TextureExtent = {8, 8, 1}};
		auto Result = GetBufferTextureCopyFootprint(Texture, Region);
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error(), ERHICopyFootprintError::OffsetAlignment);
		Region.BufferOffset = 0;
		Result = GetBufferTextureCopyFootprint(Texture, Region);
		ASSERT_TRUE(Result);
		EXPECT_EQ(Result->Size, 256u);
	}

	TEST(FRHITransferValidationTests, BufferTexturePitchesCountBlocksAndPaddedImages)
	{
		FRHITexture Texture(FRHITextureCreateDesc::Create2DArray("BC").SetExtent(7, 5).SetArraySize(2).SetFormat(EPixelFormat::BC1_UNORM));
		FRHIBufferTextureCopyRegion Region{.TextureNumArrayLayers = 2, .TextureExtent = {7, 5, 1}};
		auto Layout = GetBufferTextureCopyFootprint(Texture, Region);
		ASSERT_TRUE(Layout);
		EXPECT_EQ(Layout->RowPitch, 16u);
		EXPECT_EQ(Layout->ImagePitch, 32u);
		EXPECT_EQ(Layout->Size, 64u);
		Region.BufferRowLength = 12;
		Region.BufferImageHeight = 12;
		Layout = GetBufferTextureCopyFootprint(Texture, Region);
		ASSERT_TRUE(Layout);
		EXPECT_EQ(Layout->RowPitch, 24u);
		EXPECT_EQ(Layout->ImagePitch, 72u);
		EXPECT_EQ(Layout->Size, 144u);
		Region.BufferImageHeight = 5;
		EXPECT_EQ(GetBufferTextureCopyFootprint(Texture, Region), std::unexpected(ERHICopyFootprintError::BlockAlignment));
		Region.BufferImageHeight = 0;
		Region.BufferRowLength = 7;
		EXPECT_EQ(GetBufferTextureCopyFootprint(Texture, Region), std::unexpected(ERHICopyFootprintError::BlockAlignment));
	}

	TEST(FRHITransferValidationTests, FootprintRejectsUndefinedArithmeticAndOverflow)
	{
		FRHITexture Texture(FRHITextureCreateDesc::Create2D("Footprint", 8, 8, EPixelFormat::RGBA8_UNORM));
		for (const auto Extent : {FRHITextureExtent3D{0, 8, 1}, FRHITextureExtent3D{8, 0, 1}})
		{
			const auto Result = GetBufferTextureCopyFootprint(Texture, {.TextureExtent = Extent});
			ASSERT_FALSE(Result);
			EXPECT_EQ(Result.error(), ERHICopyFootprintError::EmptyFootprint);
		}
		const auto EmptyLayers = GetBufferTextureCopyFootprint(Texture,
			{.TextureNumArrayLayers = 0, .TextureExtent = {8, 8, 1}});
		ASSERT_FALSE(EmptyLayers);
		EXPECT_EQ(EmptyLayers.error(), ERHICopyFootprintError::EmptyFootprint);
		FRHITexture Unknown(FRHITextureCreateDesc::Create2D("Unknown", 8, 8, EPixelFormat::Unknown));
		const auto InvalidFormat = GetBufferTextureCopyFootprint(Unknown, {.TextureExtent = {8, 8, 1}});
		ASSERT_FALSE(InvalidFormat);
		EXPECT_EQ(InvalidFormat.error(), ERHICopyFootprintError::InvalidBlockLayout);
		const auto Overflow = GetBufferTextureCopyFootprint(Texture,
			{.BufferRowLength = UINT32_MAX, .BufferImageHeight = UINT32_MAX, .TextureExtent = {1, 1, 1}});
		ASSERT_FALSE(Overflow);
		EXPECT_EQ(Overflow.error(), ERHICopyFootprintError::ImagePitchOverflow);
	}

	TEST(FRHITransferValidationTests, ValidatesBufferBoundsUsageAliasingAndDestinations)
	{
		FRHIBuffer Source(FRHIBufferCreateDesc::Create(
			"Source", 128, 4, EBufferUsageFlags::SourceCopy));
		FRHIBuffer Destination(FRHIBufferCreateDesc::Create(
			"Destination", 128, 4, EBufferUsageFlags::DestinationCopy));
		std::array Regions{
			FRHIBufferCopyRegion{0, 32, 16},
			FRHIBufferCopyRegion{16, 48, 16}};
		const auto BufferCopiesResult = ValidateBufferCopies(&Source, &Destination, Regions);
		EXPECT_TRUE(BufferCopiesResult) << ToString(BufferCopiesResult.error());
		Regions[1].DestinationOffset = 40;
		const auto BufferCopiesResult2 = ValidateBufferCopies(&Source, &Destination, Regions);
		ASSERT_FALSE(BufferCopiesResult2);
		EXPECT_EQ(BufferCopiesResult2.error().Code, ERHIBufferCopyError::OverlappingDestinations);
		EXPECT_EQ(BufferCopiesResult2.error().Index, 1u);
		EXPECT_EQ(BufferCopiesResult2.error().OtherIndex, 0u);
		Regions[1] = {120, 64, 16};
		const auto BufferCopiesResult3 = ValidateBufferCopies(&Source, &Destination, Regions);
		ASSERT_FALSE(BufferCopiesResult3);

		FRHIBuffer Aliased(FRHIBufferCreateDesc::Create(
			"Aliased", 128, 4,
			EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
		const auto BufferCopiesResult4 = ValidateBufferCopies(&Aliased, &Aliased,
			std::array{FRHIBufferCopyRegion{0, 8, 16}});
		ASSERT_FALSE(BufferCopiesResult4);
		const auto BufferCopiesResult5 = ValidateBufferCopies(&Aliased, &Aliased,
			std::array{FRHIBufferCopyRegion{0, 64, 16}});
		EXPECT_TRUE(BufferCopiesResult5) << ToString(BufferCopiesResult5.error());
	}

	TEST(FRHITransferValidationTests, ValidatesCompressedBufferTextureLayoutsAndEdges)
	{
		FRHIBuffer Source(FRHIBufferCreateDesc::Create(
			"CompressedSource", 256, 0, EBufferUsageFlags::SourceCopy));
		FRHIBuffer Destination(FRHIBufferCreateDesc::Create(
			"CompressedDestination", 256, 0, EBufferUsageFlags::DestinationCopy));
		FRHITexture Texture(FRHITextureCreateDesc::Create2D(
			"Compressed", 7, 7, EPixelFormat::BC1_UNORM)
			.SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy));
		FRHIBufferTextureCopyRegion Region{
			.BufferOffset = 0,
			.TextureExtent = {7, 7, 1}};
		const auto BufferToTextureCopiesResult = ValidateBufferToTextureCopies(&Source, &Texture,
			std::span(&Region, 1));
		EXPECT_TRUE(BufferToTextureCopiesResult) << ToString(BufferToTextureCopiesResult.error());
		const auto TextureToBufferCopiesResult = ValidateTextureToBufferCopies(&Texture, &Destination,
			std::span(&Region, 1));
		EXPECT_TRUE(TextureToBufferCopiesResult) << ToString(TextureToBufferCopiesResult.error());

		Region.TextureOffset.X = 1;
		const auto BufferToTextureCopiesResult2 = ValidateBufferToTextureCopies(&Source, &Texture,
			std::span(&Region, 1));
		ASSERT_FALSE(BufferToTextureCopiesResult2);
		EXPECT_EQ(BufferToTextureCopiesResult2.error().Code,
			FRHIBufferTextureCopyError::FCode{ERHITextureCopyRegionError::BoxOutOfBounds});
		EXPECT_EQ(BufferToTextureCopiesResult2.error().Index, 0u);
		Region.TextureOffset.X = 0;
		Region.BufferRowLength = 7;
		const auto BufferToTextureCopiesResult3 = ValidateBufferToTextureCopies(&Source, &Texture,
			std::span(&Region, 1));
		ASSERT_FALSE(BufferToTextureCopiesResult3);
		EXPECT_EQ(BufferToTextureCopiesResult3.error().Code,
			FRHIBufferTextureCopyError::FCode{ERHICopyFootprintError::BlockAlignment});
		EXPECT_EQ(BufferToTextureCopiesResult3.error().Index, 0u);
		Region.BufferRowLength = 8;
		Region.BufferImageHeight = 8;
		const auto BufferToTextureCopiesResult4 = ValidateBufferToTextureCopies(&Source, &Texture,
			std::span(&Region, 1));
		EXPECT_TRUE(BufferToTextureCopiesResult4) << ToString(BufferToTextureCopiesResult4.error());
	}

	TEST(FRHITransferValidationTests, ValidatesExactTextureCopiesAndRejectsConversion)
	{
		FRHITexture Source(FRHITextureCreateDesc::CreateCube("Source")
			.SetExtent(8)
			.SetNumMips(2)
			.SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::SourceCopy));
		FRHITexture Destination(FRHITextureCreateDesc::CreateCube("Destination")
			.SetExtent(8)
			.SetNumMips(2)
			.SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::DestinationCopy));
		std::array Regions{
			FRHITextureCopyRegion{.SourceFirstArrayLayer = 2,
				.DestinationFirstArrayLayer = 4, .Extent = {8, 8, 1}},
			FRHITextureCopyRegion{.SourceMip = 1, .SourceFirstArrayLayer = 3,
				.DestinationMip = 1, .DestinationFirstArrayLayer = 5,
				.Extent = {4, 4, 1}}};
		const auto TextureCopiesResult = ValidateTextureCopies(&Source, &Destination, Regions);
		EXPECT_TRUE(TextureCopiesResult) << ToString(TextureCopiesResult.error());
		Regions[1].DestinationFirstArrayLayer = 4;
		Regions[1].DestinationMip = 0;
		const auto TextureCopiesResult2 = ValidateTextureCopies(&Source, &Destination, Regions);
		ASSERT_FALSE(TextureCopiesResult2);

		FRHITexture Different(FRHITextureCreateDesc::Create2D(
			"Different", 8, 8, EPixelFormat::BGRA8_UNORM)
			.SetFlags(ETextureCreateFlags::DestinationCopy));
		const auto TextureCopiesResult3 = ValidateTextureCopies(&Source, &Different,
			std::span(Regions).first(1));
		ASSERT_FALSE(TextureCopiesResult3);
	}

	TEST(FRHITransferValidationTests, RejectsMissingTransferIntent)
	{
		FRHIBuffer Source(FRHIBufferCreateDesc::Create(
			"Source", 16, 4, EBufferUsageFlags::None));
		FRHIBuffer Destination(FRHIBufferCreateDesc::Create(
			"Destination", 16, 4, EBufferUsageFlags::DestinationCopy));
		const auto BufferCopiesResult = ValidateBufferCopies(&Source, &Destination,
			std::span<const FRHIBufferCopyRegion>{});
		ASSERT_FALSE(BufferCopiesResult);
	}

	TEST(FRHITransferValidationTests, CopiesSingleCubeMipIntoSecondCubeSlot)
	{
		FRHITexture Source(FRHITextureCreateDesc::CreateCube("Filtered")
			.SetExtent(8).SetNumMips(2).SetFormat(EPixelFormat::RGBA16_FLOAT)
			.SetFlags(ETextureCreateFlags::SourceCopy));
		FRHITexture Destination(FRHITextureCreateDesc::CreateCubeArray("Captures")
			.SetExtent(8).SetNumMips(2).SetArraySize(12).SetFormat(EPixelFormat::RGBA16_FLOAT)
			.SetFlags(ETextureCreateFlags::DestinationCopy));
		std::array Regions{FRHITextureCopyRegion{.SourceMip = 1, .DestinationMip = 1,
			.DestinationFirstArrayLayer = 6, .NumArrayLayers = 6, .Extent = {4, 4, 1}}};
		EXPECT_TRUE(ValidateTextureCopies(&Source, &Destination, Regions));
		++Regions[0].DestinationFirstArrayLayer;
		EXPECT_FALSE(ValidateTextureCopies(&Source, &Destination, Regions));
	}

	TEST(FRHITransferValidationTests, AcceptsArrayTextureCopiesWithinLayerBounds)
	{
		for (const bool bCubeArray : {false, true})
		{
			auto Desc = bCubeArray
				? FRHITextureCreateDesc::CreateCubeArray("Array")
				: FRHITextureCreateDesc::Create2DArray("Array");
			Desc.SetExtent(8, 8).SetArraySize(bCubeArray ? 12 : 4)
				.SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy);
			FRHITexture Source(Desc);
			FRHITexture Destination(Desc);
			FRHIBuffer Buffer(FRHIBufferCreateDesc::Create("Transfer", 128, 1,
				EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
			const uint32 Layer = bCubeArray ? 5 : 1;
			FRHIBufferTextureCopyRegion BufferRegion{
				.TextureFirstArrayLayer = Layer, .TextureNumArrayLayers = 2,
				.TextureExtent = {4, 4, 1}};
			EXPECT_TRUE(ValidateBufferToTextureCopies(&Buffer, &Source,
				std::span(&BufferRegion, 1)));
			EXPECT_TRUE(ValidateTextureToBufferCopies(&Source, &Buffer,
				std::span(&BufferRegion, 1)));
			FRHITextureCopyRegion TextureRegion{
				.SourceFirstArrayLayer = Layer,
				.DestinationFirstArrayLayer = Layer + 1,
				.NumArrayLayers = 2,
				.Extent = {4, 4, 1}};
			EXPECT_TRUE(ValidateTextureCopies(&Source, &Destination,
				std::span(&TextureRegion, 1)));
			BufferRegion.TextureFirstArrayLayer = Desc.ArraySize - 1;
			EXPECT_FALSE(ValidateBufferToTextureCopies(&Buffer, &Source,
				std::span(&BufferRegion, 1)));
		}
	}
} // namespace Durin
