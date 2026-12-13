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
		if (Request.ShouldCancel && Request.ShouldCancel()) return std::unexpected("Texture build cancelled.");
		if (!TextureCompressorPrivate::IsSupportedBuildTarget(Request.TargetPlatform, Request.TargetProfile))
			return std::unexpected("Cube build target is invalid.");
		FTextureCubeFaceImages Projected;
		const FTextureCubeFaceImages* Faces;
		bool bSRGB = true;
		if (const auto* Input = std::get_if<FTextureCubePanoramaRecipe>(&Request.Pixels))
		{
			if (Input->Settings.Output == ETextureCubeOutput::HDR)
				return TextureCubeBuilder::BuildHDRTextureCube(Input->Panorama.get(), Input->Settings, Request.ShouldCancel);
			if (Input->Settings.Output != ETextureCubeOutput::LDR)
				return std::unexpected("Invalid cube output.");
			auto Result = TextureCubeBuilder::ProjectPanoramaToLDR(Input->Panorama.get(), Input->Settings, Request.ShouldCancel);
			if (!Result) return std::unexpected(std::move(Result.error().Diagnostic));
			Projected = std::move(*Result);
			Faces = &Projected;
		}
		else
		{
			const auto& InputFaces = std::get<FTextureCubeLDRBuildInput>(Request.Pixels);
			Faces = &InputFaces.FaceImages.get();
			bSRGB = InputFaces.bSRGB;
		}
		const auto& SourceData = *Faces;
		if (!SourceData.IsValid()) return std::unexpected("TextureCube canonical build request is invalid.");
		const auto PixelFormat = TextureMipBuilder::SelectPixelFormat(Request.TargetPlatform, ETextureUsage::Color, bSRGB, SourceData.TransparencyMask != 0);
		const TextureMipBuilder::FBuildExecutionOptions Execution{.ShouldCancel = Request.ShouldCancel};
		FTextureCubePlatformData PlatformData;
		for (size_t Index = 0; Index < TextureCubeFaceCount; ++Index)
		{
			auto BuildResult = TextureMipBuilder::BuildTextureMips({
				.SourceMips = std::span(&SourceData.Faces[Index], 1),
				.Settings = {.bSRGB = bSRGB},
				.PixelFormat = PixelFormat}, &Execution);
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
