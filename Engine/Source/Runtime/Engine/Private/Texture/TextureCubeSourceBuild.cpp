#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "TextureBuildInternal.h"
#include "TextureDerivedDataBuild.h"
#include "TexturePlatformSharedOutput.h"
#include "TextureDerivedDataKey.h"
#include "Texture/TextureDerivedData.h"

namespace Durin
{
#if DURIN_WITH_EDITOR

	static auto PrepareCubeDefinition(const TexturePrivate::FCubeBuildSource& Input,
		ECookTargetPlatform Platform, ECookTargetProfile Profile)
		-> std::expected<DerivedData::FBuildDefinition, FTextureBuildError>
	{
		const auto& Source = Input.Source;
		uint64 BuilderVersion = Input.BuilderVersion;
		if (!BuilderVersion)
		{
			constexpr auto Kind = ETextureBuildKind::TextureCube;
			auto* Module = ITextureCompressorModule::Get();
			BuilderVersion = Module ? Module->GetBuildVersion(Kind) : 0;
			if (!BuilderVersion) return std::unexpected(TexturePrivate::BuilderError(Module, Kind));
		}
		const bool Panorama = Source.GetKind() == ETextureSourceKind::LongLatCube;
		const bool Float = Source.GetFormat() == ETextureSourceFormat::RGBA32_FLOAT;
		if (!Source.IsValid() || Source.GetOwner() || !Source.GetSourceChannelCount()
			|| !TexturePrivate::HasCanonicalLevels(Source) || Source.GetDepth() != 1
			|| (Panorama && (Source.GetNumSlices() != 1 || Source.GetLayers().front().NumMips != 1))
			|| (!Panorama && (Source.GetKind() != ETextureSourceKind::TextureCube || Source.GetNumSlices() != TextureCubeFaceCount
				|| Source.GetWidth() != Source.GetHeight() || Source.GetWidth() > MaximumTextureCubeDimension
				|| Source.GetFormat() != ETextureSourceFormat::RGBA8 || Source.GetTransparencyMask() > 63))
			// Older sources may omit gamma. The panorama encoding is fixed by the pixel format.
			|| (Panorama && Source.GetGammaSpace() != ETextureSourceGammaSpace::Unknown
				&& Source.GetGammaSpace() != (Float ? ETextureSourceGammaSpace::Linear : ETextureSourceGammaSpace::SRGB))
			|| (Float && (Source.GetSourceChannelCount() != 4 || Source.HasTransparency())))
			return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
				ETextureBuildStage::Normalize, "TextureCube source is not canonical."});
		auto Definition = TexturePrivate::MakeTextureCubeSessionDefinition({
			.SourceLayout = Panorama ? ETextureCubeBuildSourceLayout::EquirectangularPanorama : ETextureCubeBuildSourceLayout::SixFaces,
			.SourceFormat = Source.GetFormat(), .Output = Input.Output,
			.FaceDimension = Panorama ? Input.FaceDimension : 0,
			.ExposureEV = Panorama && Input.Exposure != 0.0f ? Input.Exposure : 0.0f,
			.bSRGB = Input.bSRGB, .BuilderVersion = BuilderVersion,
			.TargetPlatform = Platform, .TargetProfile = Profile});
		if (!Definition) return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
			ETextureBuildStage::Normalize, "Invalid TextureCube build definition."});
		return std::move(*Definition);
	}

	auto TexturePrivate::BuildTextureCubeSourceAsync(const FCubeBuildSource& Input, DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion) -> void
	{
		auto Definition = PrepareCubeDefinition(Input, GetHostCookPlatform(), ECookTargetProfile::Game);
		if (!Definition) return Completion(FailedBuild(std::move(Definition.error().Diagnostic)));
		BuildAsync(std::move(*Definition), MakeTextureCubeInputResolver(Input.Source),
			Owner, std::move(Completion));
	}
#endif

	auto TexturePrivate::BuildTextureCubeSource(const FCubeBuildSource& Input, ECookTargetPlatform Platform,
		ECookTargetProfile Profile, bool bPersist, DerivedData::FRequestOwner* RequestOwner)
		-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>
	{
#if !DURIN_WITH_EDITOR
		return std::unexpected(FTextureBuildError{ETextureBuildFailure::Unavailable,
			ETextureBuildStage::Module, "TextureCube authoring is unavailable."});
#else
		auto Definition = PrepareCubeDefinition(Input, Platform, Profile);
		if (!Definition) return std::unexpected(std::move(Definition.error()));
		auto Built = TexturePrivate::Build(std::move(*Definition),
			MakeTextureCubeInputResolver(Input.Source),
			TexturePrivate::BuildPolicy(bPersist), RequestOwner);
		if (Built.Ddc.Status != DerivedData::EStatus::Ok) return std::unexpected(GetBuildError(Built));
		return AssembleTextureCubeSharedOutput(*Built.Layout);
#endif
	}

}

#endif
