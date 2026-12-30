#include "TextureDerivedDataBuild.h"
#include "Serialization/MemoryArchive.h"
#if DURIN_WITH_EDITOR
#include "Texture/ITextureCompressorModule.h"
#include "Texture/TextureCube.h"
#include "TexturePlatformSharedOutput.h"

namespace Durin::TexturePrivate
{
	using namespace DerivedData;
	namespace
	{
		auto Settings(const FBuildContext& Context) -> std::expected<FTextureCubeBuildKeyInput, std::string>
		{
			const auto* Layout = Context.FindConstant<uint64>("Layout");
			const auto* Format = Context.FindConstant<uint64>("SourceFormat");
			const auto* Output = Context.FindConstant<uint64>("Output");
			const auto* Dimension = Context.FindConstant<uint64>("FaceDimension");
			const auto* Exposure = Context.FindConstant<float>("ExposureEV");
			const auto* SRGB = Context.FindConstant<bool>("SRGB");
			const auto* BuilderVersion = Context.FindConstant<uint64>("BuilderVersion");
			const auto* Platform = Context.FindConstant<uint64>("TargetPlatform");
			const auto* Profile = Context.FindConstant<uint64>("TargetProfile");
			if (!Format || (*Format != uint64(ETextureSourceFormat::RGBA8) && *Format != uint64(ETextureSourceFormat::RGBA32_FLOAT))
				|| !Output || *Output > uint64(ETextureCubeOutput::HDR)
				|| !Layout || !Dimension || !Exposure || !SRGB || !BuilderVersion || !*BuilderVersion || !Platform || !Profile
				|| *Layout > 1 || *Dimension > MaximumTextureCubeDimension
				|| (*Platform != static_cast<uint64>(ECookTargetPlatform::Win64)
					&& *Platform != static_cast<uint64>(ECookTargetPlatform::MacOS))
				|| *Profile != static_cast<uint64>(ECookTargetProfile::Game))
				return std::unexpected("Cube build constants are invalid.");
			FTextureCubeBuildKeyInput Result{.SourceLayout = static_cast<ETextureCubeBuildSourceLayout>(*Layout),
				.SourceFormat = ETextureSourceFormat(*Format), .Output = ETextureCubeOutput(*Output),
				.FaceDimension = static_cast<uint32>(*Dimension), .ExposureEV = *Exposure, .bSRGB = *SRGB,
				.BuilderVersion = *BuilderVersion, .TargetPlatform = static_cast<ECookTargetPlatform>(*Platform),
				.TargetProfile = static_cast<ECookTargetProfile>(*Profile)};
			if (!Result.IsValid())
				return std::unexpected("Cube normalization constants are invalid.");
			return Result;
		}

		class FCubeFunction final : public IBuildFunction
		{
		public:
			auto GetName() const -> std::string_view override { return "Durin.TextureCube"; }
			auto GetVersion() const -> uint32 override { return TextureCubeBuildFunctionVersion; }
			auto Configure(FBuildConfigContext& Context) const -> void override
			{ const auto D = GetTextureBuildDescriptor(ETextureBuildKind::TextureCube); Context.SetConstantsSchema(D.ConstantsSchema); Context.SetOutput(D.OutputType, D.OutputSchema); Context.SetCacheBucket(D.Bucket); }
			auto Build(FBuildContext& Context) const -> void override
			{
				auto Fail = [&](std::string Text) { Context.AddError(std::move(Text)); };
				auto* Module = ITextureCompressorModule::Get();
				if (!Module) return Context.FailExecution("The TextureCompressor module is unavailable.");
				const auto* BuilderVersion = Context.FindConstant<uint64>("BuilderVersion");
				if (!BuilderVersion || !*BuilderVersion || *BuilderVersion != Module->GetBuildVersion(ETextureBuildKind::TextureCube))
					return Context.FailExecution("TextureCube builder identity does not match the action.");
				auto Options = Settings(Context); if (!Options) return Fail(std::move(Options.error()));
				const bool Float = Options->SourceFormat == ETextureSourceFormat::RGBA32_FLOAT;
				const bool LongLat = Options->SourceLayout == ETextureCubeBuildSourceLayout::EquirectangularPanorama;
				const auto Kind = LongLat ? ETextureSourceKind::LongLatCube : ETextureSourceKind::TextureCube;
				const auto* Source = Context.FindInput("Source");
				if (!Source || !MatchesTextureSourceInputFormat(Source->Identity, Kind, Options->SourceFormat)
					|| Source->Values.empty() || (LongLat && Source->Values.size() != 1)) return Fail("Cube input representation is invalid.");
				FMemoryReader Metadata(Source->Metadata.GetBytes(), {.MaximumTotalBytes = 16});
				uint32 Width = 0, Height = 0, Channels = 0, Transparency = 0;
				if (!Metadata.ReadInteger<uint32>(Width) || !Metadata.ReadInteger<uint32>(Height) || !Metadata.ReadInteger<uint32>(Channels) || !Metadata.ReadInteger<uint32>(Transparency)
					|| !Metadata.IsAtEnd() || !Width || !Height || Width > MaximumTextureCubePanoramaDimension || Height > MaximumTextureCubePanoramaDimension
					|| !Channels || Channels > 4 || Transparency > 63 || (Float && (Channels != 4 || Transparency != 0)))
					return Fail("Cube input metadata is invalid.");
				FTextureCubeFaceImages Faces;
				Image::FImage Panorama;
				const auto Levels = ReadSlicedTextureMips(*Source, Width);
				if (Levels.empty()) return Fail("Cube input mip chain is invalid.");
				if (LongLat)
				{
					auto Image = Image::FImage::TryCreate({.Width = Width, .Height = Height,
						.Format = Float ? Image::ERawImageFormat::RGBA32F : Image::ERawImageFormat::RGBA8,
						.GammaSpace = Float ? Image::EImageGammaSpace::Linear : Image::EImageGammaSpace::SRGB}, Levels.front());
					if (!Image) return Fail(Image.error().ToString());
					Panorama = std::move(*Image);
				}
				else
				{
					if (Width != Height) return Fail("Cube faces must be square.");
					for (uint32 Index = 0; Index < Levels.size(); ++Index)
						if (!Faces.AppendLevel(Width >> Index, Levels[Index])) return Fail("Invalid cube mip layout.");
				}
				Faces.SourceChannelCount = static_cast<uint8>(Channels); Faces.TransparencyMask = static_cast<uint8>(Transparency);
				FTextureCubeBuildInput Request{.Pixels = FTextureCubeFacesBuildInput{std::cref(Faces), {Options->bSRGB}},
					.TargetPlatform = Options->TargetPlatform, .TargetProfile = Options->TargetProfile};
				if (LongLat) Request.Pixels = FTextureCubePanoramaBuildInput{Panorama.GetView(),
					{Options->FaceDimension, Options->ExposureEV, Options->Output}};
				if (Context.IsCanceled()) return;
				auto Built = Module->BuildTextureCube(Request);
				if (Context.IsCanceled()) return;
				if (!Built) return Context.FailExecution(std::move(Built.error()));
				if (auto Error = WriteTextureCubeSharedOutput(Context, *Built, Options->TargetPlatform, Options->TargetProfile); !Error.empty())
					Context.FailExecution(std::move(Error));
			}
		};
	}
	auto MakeTextureCubeBuildFunction() -> std::shared_ptr<const IBuildFunction>
	{ return std::make_shared<FCubeFunction>(); }
	auto MakeTextureCubeInputResolver(const FTextureSource& Source) -> std::shared_ptr<const IBuildInputResolver>
	{ return MakeSlicedTextureResolver(Source); }
	auto MakeTextureCubeSessionDefinition(const FTextureCubeBuildKeyInput& Input) -> std::expected<FBuildDefinition, FBuildDefinitionError>
	{
		if (!Input.IsValid()) return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidConstant, "TextureCube"});
		FBuildDefinitionBuilder Builder("Durin.TextureCube");
		Builder.AddConstant("BuilderVersion", Input.BuilderVersion).AddConstant("Layout", uint64(Input.SourceLayout)).AddConstant("SRGB", Input.bSRGB)
			.AddConstant("SourceFormat", uint64(Input.SourceFormat)).AddConstant("Output", uint64(Input.Output))
			.AddConstant("FaceDimension", uint64(Input.FaceDimension)).AddConstant("ExposureEV", Input.ExposureEV)
			.AddConstant("TargetPlatform", uint64(Input.TargetPlatform))
			.AddConstant("TargetProfile", uint64(Input.TargetProfile)).AddInput("Source", "CapturedSource");
		return std::move(Builder).Build();
	}
}
#endif
