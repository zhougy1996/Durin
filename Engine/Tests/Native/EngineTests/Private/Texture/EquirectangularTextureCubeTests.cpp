#include "Image/ImageDecoder.h"
#include "Texture/TextureCubeBuilder.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureSource.h"

#include <gtest/gtest.h>

namespace Durin::TextureCubeBuilder
{
	namespace
	{
		auto FixturePath(std::string_view Name) -> std::string
		{
			return (std::filesystem::path(DURIN_TEST_DATA_DIR) / "EquirectangularPanorama" / Name).generic_string();
		}

		auto FacePixel(const FTextureCubeFaceImages& Cube, ETextureCubeFace Face,
			uint32 X = 0, uint32 Y = 0) -> std::array<uint8, 4>
		{
			const Image::FImage& Source = Cube.Faces[static_cast<size_t>(Face)];
			const size_t Offset = (static_cast<size_t>(Y) * Source.GetInfo().Width + X) * 4;
			return {
				std::to_integer<uint8>(Source.GetPixels()[Offset]),
				std::to_integer<uint8>(Source.GetPixels()[Offset + 1]),
				std::to_integer<uint8>(Source.GetPixels()[Offset + 2]),
				std::to_integer<uint8>(Source.GetPixels()[Offset + 3]),
			};
		}
	} // namespace

	TEST(FEquirectangularTextureCubeTests, ProjectsLDRPrincipalAxesSeamAndPoles)
	{
		auto Decoded = Image::DecodeImageFromFile(FixturePath("AnalyticalLDR.tga"));
		ASSERT_TRUE(Decoded) << Image::ToString(Decoded.error());
		auto Panorama = Decoded->ToImage(Image::EImageGammaSpace::SRGB);
		ASSERT_TRUE(Panorama);
		auto Projection = ProjectPanoramaToLDR(Panorama->GetView(), {.FaceDimension = 1});
		ASSERT_TRUE(Projection) << Projection.error().Diagnostic;
		const auto& Cube = *Projection;
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveX), (std::array<uint8, 4>{0, 255, 0, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::NegativeX), (std::array<uint8, 4>{255, 0, 0, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveY), (std::array<uint8, 4>{255, 255, 0, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::NegativeY), (std::array<uint8, 4>{0, 0, 255, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveZ), (std::array<uint8, 4>{255, 0, 255, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::NegativeZ), (std::array<uint8, 4>{0, 255, 255, 255}));
	}

	TEST(FEquirectangularTextureCubeTests, InterpolatesLDRInLinearSpaceAndWrapsTheLongitudeSeam)
	{
		Image::FDecodedImage Panorama;
		Panorama.Width = 2;
		Panorama.Height = 1;
		Panorama.SourceChannelCount = 4;
		Panorama.Pixels = {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{255},
			std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};

		auto ImageValue = Panorama.ToImage(Image::EImageGammaSpace::SRGB);
		ASSERT_TRUE(ImageValue);
		auto Projection = ProjectPanoramaToLDR(ImageValue->GetView(), {.FaceDimension = 1});
		ASSERT_TRUE(Projection) << Projection.error().Diagnostic;
		const auto& Cube = *Projection;
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveX), (std::array<uint8, 4>{188, 188, 188, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::NegativeX), (std::array<uint8, 4>{188, 188, 188, 255}));
	}

	TEST(FEquirectangularTextureCubeTests, ProjectsRadianceGoldenValuesAndExposure)
	{
		auto Decoded = Image::DecodeRadianceHDRFromFile(FixturePath("AnalyticalHDR.hdr"));
		ASSERT_TRUE(Decoded) << Image::ToString(Decoded.error());
		auto Panorama = Decoded->ToImage();
		ASSERT_TRUE(Panorama);
		auto Projection = ProjectPanoramaToLDR(Panorama->GetView(), {.FaceDimension = 1});
		ASSERT_TRUE(Projection) << Projection.error().Diagnostic;
		const auto& Cube = *Projection;
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveX), (std::array<uint8, 4>{232, 245, 252, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::NegativeX), (std::array<uint8, 4>{115, 165, 206, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveY), (std::array<uint8, 4>{245, 252, 255, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::NegativeY), (std::array<uint8, 4>{206, 232, 245, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveZ), (std::array<uint8, 4>{252, 206, 115, 255}));
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::NegativeZ), (std::array<uint8, 4>{255, 252, 232, 255}));

		auto Gray = Image::FDecodedFloatImage{.Pixels = std::vector<float>(6, 0.18f), .Width = 2, .Height = 1}.ToImage();
		ASSERT_TRUE(Gray);
		auto Exposed = ProjectPanoramaToLDR(Gray->GetView(), {.FaceDimension = 1, .ExposureEV = 2.0f});
		ASSERT_TRUE(Exposed) << Exposed.error().Diagnostic;
		EXPECT_EQ(FacePixel(*Exposed, ETextureCubeFace::PositiveX), (std::array<uint8, 4>{221, 221, 221, 255}));
	}

	TEST(FEquirectangularTextureCubeTests, HDRConstantRadianceSurvivesEveryOrdinaryMip)
	{
		std::array<float, 32> Pixels;
		for (size_t Index = 0; Index < 8; ++Index)
		{
			Pixels[Index * 4] = 2.0f;
			Pixels[Index * 4 + 1] = 4.0f;
			Pixels[Index * 4 + 2] = 8.0f;
			Pixels[Index * 4 + 3] = 1.0f;
		}
		std::string Error;
		const auto Bytes = std::as_bytes(std::span(Pixels));
		auto ImageResult1 = Image::FImage::TryCreate({.Width = 4, .Height = 2,
			.Format = Image::ERawImageFormat::RGBA32F, .GammaSpace = Image::EImageGammaSpace::Linear}, FByteBuffer(Bytes.begin(), Bytes.end()));
		Error = ImageResult1 ? std::string{} : ImageResult1.error().ToString();
		ASSERT_TRUE(ImageResult1) << Error;
		auto Panorama = std::move(*ImageResult1);
		const auto BuiltCube = BuildHDRTextureCube(Panorama.GetView(),
			{.FaceDimension = 8, .ExposureEV = 1.0f, .Output = ETextureCubeOutput::HDR});
		Error = BuiltCube ? std::string{} : BuiltCube.error();
		ASSERT_TRUE(BuiltCube) << Error;
		const auto& Cube = *BuiltCube;
		for (const auto& Face : Cube.Faces)
		{
			ASSERT_EQ(Face.Mips.size(), 4u);
			for (const auto& Mip : Face.Mips)
				for (size_t Offset = 0; Offset < Mip.Pixels.size(); Offset += 16)
				{
					std::array<float, 4> Pixel;
					std::memcpy(Pixel.data(), Mip.Pixels.data() + Offset, 16);
					EXPECT_EQ(Pixel, (std::array<float, 4>{4, 8, 16, 1}));
				}
		}
		const auto Oversized = BuildHDRTextureCube(Panorama.GetView(),
			{.FaceDimension = 513, .Output = ETextureCubeOutput::HDR});
		Error = Oversized ? std::string{} : Oversized.error();
		ASSERT_FALSE(Oversized) << Error;
		EXPECT_FALSE(Oversized.error().empty());
		const auto Overexposed = BuildHDRTextureCube(Panorama.GetView(),
			{.FaceDimension = 8, .ExposureEV = 16, .Output = ETextureCubeOutput::HDR});
		Error = Overexposed ? std::string{} : Overexposed.error();
		EXPECT_FALSE(Overexposed) << Error;
	}

	TEST(FEquirectangularTextureCubeTests, RejectsInvalidDimensionsStorageExposureAndAllocationLimits)
	{
		FEquirectangularTextureCubeProjectionSettings Settings;
		uint32 FaceDimension = 99;
		const auto ZeroDimensions = ValidateEquirectangularTextureCubeProjection(0, 0, Settings, false, FaceDimension);
		ASSERT_FALSE(ZeroDimensions);
		EXPECT_EQ(FaceDimension, 0u);
		EXPECT_EQ(ZeroDimensions.error().CubeInputCause, ETextureCubeValidationError::EmptyDimensions);
		const auto AspectRatio = ValidateEquirectangularTextureCubeProjection(8, 3, Settings, false, FaceDimension);
		ASSERT_FALSE(AspectRatio);
		EXPECT_EQ(AspectRatio.error().CubeInputCause, ETextureCubeValidationError::AspectRatio);
		const auto OverBudget = ValidateEquirectangularTextureCubeProjection(16384, 8192, Settings, false, FaceDimension);
		ASSERT_FALSE(OverBudget);
		EXPECT_EQ(OverBudget.error().CubeInputCause, ETextureCubeValidationError::PixelLimit);

		Settings.FaceDimension = MaximumProjectedTextureCubeFaceDimension + 1;
		const auto OversizedFace = ValidateEquirectangularTextureCubeProjection(8, 4, Settings, false, FaceDimension);
		ASSERT_FALSE(OversizedFace);
		EXPECT_EQ(OversizedFace.error().CubeInputCause, ETextureCubeValidationError::FaceDimensionLimit);

		Image::FDecodedFloatImage HDR{.Pixels = std::vector<float>(6, 1.0f), .Width = 2, .Height = 1};
		HDR.Pixels[0] = std::numeric_limits<float>::quiet_NaN();
		auto Invalid = HDR.ToImage();
		ASSERT_TRUE(Invalid);
		auto NonfiniteHDR = ProjectPanoramaToLDR(Invalid->GetView(), {});
		ASSERT_FALSE(NonfiniteHDR);
		EXPECT_EQ(NonfiniteHDR.error().CubeInputCause, ETextureCubeValidationError::InvalidRadiance);
		auto InvalidExposure = ProjectPanoramaToLDR(Invalid->GetView(), {.ExposureEV = 17.0f});
		ASSERT_FALSE(InvalidExposure);
		EXPECT_EQ(InvalidExposure.error().CubeInputCause, ETextureCubeValidationError::Exposure);
	}

	TEST(FEquirectangularTextureCubeTests, FaceImagesShareSourceStorageAndRetainMetadataAfterOwnerRelease)
	{
		FTextureCubeFaceImages Faces;
		for (size_t Index = 0; Index < TextureCubeFaceCount; ++Index)
		{
			auto FaceImage = Image::FImage::TryCreate({.Width = 2, .Height = 2,
				.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(16, static_cast<std::byte>(Index + 1)));
			ASSERT_TRUE(FaceImage);
			Faces.Faces[Index] = std::move(*FaceImage);
		}
		Faces.SourceChannelCount = 4;
		Faces.TransparencyMask = 0x21;
		FTextureCubeFaceImages Decoded;
		{
			FTextureSource Source;
			ASSERT_TRUE(Source.InitCube(Faces));
			const auto Identity = Source.GetIdentity();
			Decoded = ReadTextureCubeFaces(Source);
			ASSERT_TRUE(Decoded.IsValid());
			const auto Payload = Source.GetMipData().GetData();
			for (const auto& Face : Decoded.Faces)
				EXPECT_TRUE(Face.GetView().GetBuffer().SharesStorageWith(Payload));
			FTextureSource RoundTrip;
			ASSERT_TRUE(RoundTrip.InitCube(Decoded));
			Decoded.TransparencyMask = 0x80;
			EXPECT_FALSE(RoundTrip.InitCube(Decoded));
			Decoded.TransparencyMask = Faces.TransparencyMask;
			EXPECT_EQ(RoundTrip.GetIdentity(), Identity);
		}
		EXPECT_EQ(Decoded.SourceChannelCount, Faces.SourceChannelCount);
		EXPECT_EQ(Decoded.TransparencyMask, 0x21);
		for (size_t Index = 0; Index < TextureCubeFaceCount; ++Index)
		{
			EXPECT_EQ(Decoded.Faces[Index].GetPixels().size(), 16u);
			EXPECT_EQ(Decoded.Faces[Index].GetPixels().front(), static_cast<std::byte>(Index + 1));
		}
		Decoded.SourceChannelCount = 0;
		EXPECT_FALSE(Decoded.IsValid());
		Decoded.SourceChannelCount = 5;
		EXPECT_FALSE(Decoded.IsValid());
	}

	TEST(FEquirectangularTextureCubeTests, PropagatesProjectedTransparency)
	{
		Image::FDecodedImage Panorama;
		Panorama.Width = 2;
		Panorama.Height = 1;
		Panorama.SourceChannelCount = 4;
		Panorama.Pixels = {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
			std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};

		auto ImageValue = Panorama.ToImage(Image::EImageGammaSpace::SRGB);
		ASSERT_TRUE(ImageValue);
		auto Projection = ProjectPanoramaToLDR(ImageValue->GetView(), {.FaceDimension = 1});
		ASSERT_TRUE(Projection) << Projection.error().Diagnostic;
		const auto& Cube = *Projection;
		EXPECT_NE(Cube.TransparencyMask, 0u);
		EXPECT_EQ(FacePixel(Cube, ETextureCubeFace::PositiveX)[3], 128u);
	}
	// Frozen before the cleanup: nonuniform inputs exercise every face, alpha,
	// exposure, and every ordinary HDR mip, rather than only principal-axis pixels.
	TEST(FEquirectangularTextureCubeTests, PreservesCompleteProjectionAndHDRMipBytes)
	{
		Image::FDecodedImage LDR{.Width = 8, .Height = 4, .SourceChannelCount = 4};
		LDR.Pixels.resize(8 * 4 * 4);
		for (size_t Index = 0; Index < LDR.Pixels.size(); ++Index)
			LDR.Pixels[Index] = static_cast<std::byte>((Index * 37 + 19) & 255);
		Image::FDecodedFloatImage HDR{.Width = 8, .Height = 4};
		HDR.Pixels.resize(8 * 4 * 3);
		for (size_t Index = 0; Index < HDR.Pixels.size(); ++Index)
			HDR.Pixels[Index] = 0.25f + static_cast<float>((Index * 13) % 31) / 8.0f;
		auto LDRImage = LDR.ToImage(Image::EImageGammaSpace::SRGB);
		ASSERT_TRUE(LDRImage);
		auto LDRCube = ProjectPanoramaToLDR(LDRImage->GetView(), {.FaceDimension = 3});
		ASSERT_TRUE(LDRCube);
		std::array<float, 8 * 4 * 4> Pixels;
		for (size_t Index = 0; Index < 32; ++Index)
		{
			std::copy_n(HDR.Pixels.data() + Index * 3, 3, Pixels.data() + Index * 4);
			Pixels[Index * 4 + 3] = std::numeric_limits<float>::quiet_NaN();
		}
		const auto Bytes = std::as_bytes(std::span(Pixels));
		auto Panorama = Image::FImage::TryCreate({.Width = 8, .Height = 4,
			.Format = Image::ERawImageFormat::RGBA32F, .GammaSpace = Image::EImageGammaSpace::Linear},
			FByteBuffer(Bytes.begin(), Bytes.end()));
		ASSERT_TRUE(Panorama);
		auto ToneMappedCube = ProjectPanoramaToLDR(Panorama->GetView(), {.FaceDimension = 3, .ExposureEV = -1});
		ASSERT_TRUE(ToneMappedCube);
		auto BuiltRadiance = BuildHDRTextureCube(Panorama->GetView(),
			{.FaceDimension = 4, .ExposureEV = 1, .Output = ETextureCubeOutput::HDR});
		ASSERT_TRUE(BuiltRadiance);
		const auto& RadianceCube = *BuiltRadiance;
		FXxHash128Builder LDRHash, ToneMappedHash, RadianceHash;
		for (size_t Face = 0; Face < TextureCubeFaceCount; ++Face)
		{
			LDRHash.Update(LDRCube->Faces[Face].GetPixels());
			ToneMappedHash.Update(ToneMappedCube->Faces[Face].GetPixels());
			ASSERT_EQ(RadianceCube.Faces[Face].Mips.size(), 3u);
			for (const auto& Mip : RadianceCube.Faces[Face].Mips) RadianceHash.Update(Mip.Pixels);
		}
		EXPECT_EQ(LDRHash.Finalize().ToString(), "3ea360b814c8e9bb0b44ffafbfe5bdbf");
		EXPECT_EQ(ToneMappedHash.Finalize().ToString(), "690fd93a171527a3d147d76ed9099565");
		EXPECT_EQ(RadianceHash.Finalize().ToString(), "60752cfba5b12d62052544a217f03e38");
		EXPECT_EQ(LDRCube->TransparencyMask, 0x3f);
		EXPECT_EQ(ToneMappedCube->TransparencyMask, 0);
	}

}
