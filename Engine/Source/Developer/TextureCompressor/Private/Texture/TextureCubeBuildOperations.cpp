#include "Texture/TextureCubeBuildOperations.h"

#include "Texture/TextureBuildTarget.h"
#include "Texture/TextureMipBuilder.h"
#include "Texture/TextureCubeBuilder.h"

namespace Durin
{
	namespace
	{
		constexpr std::array<std::string_view, TextureCubeFaceCount> FaceNames = {
			"PositiveX", "NegativeX", "PositiveY", "NegativeY", "PositiveZ", "NegativeZ"};
	}

	auto BuildTextureCube(const FTextureCubeBuildInput& Request) -> std::expected<FTextureCubePlatformData, std::string>
	{
		if (!TextureCompressorPrivate::IsSupportedBuildTarget(Request.TargetPlatform, Request.TargetProfile))
			return std::unexpected("Cube build target is invalid.");
		FTextureCubeFaceImages Projected;
		const FTextureCubeFaceImages* Faces;
		bool bSRGB = true;
		if (const auto* Input = std::get_if<FTextureCubePanoramaBuildInput>(&Request.Pixels))
		{
			if (Input->Settings.Output == ETextureCubeOutput::HDR)
				return TextureCubeBuilder::BuildHDRTextureCube(Input->Image, Input->Settings);
			if (Input->Settings.Output != ETextureCubeOutput::LDR)
				return std::unexpected("Invalid cube output.");
			auto Result = TextureCubeBuilder::ProjectPanoramaToLDR(Input->Image, Input->Settings);
			if (!Result) return std::unexpected(std::move(Result.error().Diagnostic));
			Projected = std::move(*Result);
			Faces = &Projected;
		}
		else
		{
			const auto& InputFaces = std::get<FTextureCubeFacesBuildInput>(Request.Pixels);
			Faces = &InputFaces.FaceImages.get();
			bSRGB = InputFaces.Settings.bSRGB;
		}
		const auto& SourceData = *Faces;
		if (!SourceData.IsValid()) return std::unexpected("TextureCube canonical build request is invalid.");
		const auto PixelFormat = TextureMipBuilder::SelectPixelFormat(Request.TargetPlatform, ETextureUsage::Color, bSRGB, SourceData.TransparencyMask != 0);
		FTextureCubePlatformData PlatformData;
		for (size_t Index = 0; Index < TextureCubeFaceCount; ++Index)
		{
			std::vector<Image::FImage> Chain;
			Chain.reserve(1 + SourceData.LowerMips.size());
			Chain.push_back(SourceData.Faces[Index]);
			for (const auto& Level : SourceData.LowerMips) Chain.push_back(Level[Index]);
			auto BuildResult = TextureMipBuilder::BuildTextureMips({
				.SourceMips = Chain,
				.Settings = {.bSRGB = bSRGB},
				.PixelFormat = PixelFormat});
			if (!BuildResult)
				return std::unexpected(std::format("{} face platform build failed: {}", FaceNames[Index], BuildResult.error()));
			PlatformData.Faces[Index] = std::move(BuildResult->PlatformData);
		}
		PlatformData.PixelFormat = PlatformData.Faces[0].PixelFormat;
		if (!PlatformData.IsValid())
			return std::unexpected("Cube texture platform data is inconsistent.");
		return PlatformData;
	}
}
