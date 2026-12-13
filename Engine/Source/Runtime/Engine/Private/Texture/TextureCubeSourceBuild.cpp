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

	static auto PrepareCubeDefinition(const FTextureSource& Source, bool bSRGB,
		uint32 FaceDimension, float Exposure, ECookTargetPlatform Platform, ECookTargetProfile Profile,
		const TexturePrivate::FPreparedTextureCubeBuild* Prepared)
		-> std::expected<DerivedData::FBuildDefinition, FTextureBuildError>
	{
		uint64 BuilderVersion;
		if (Prepared)
		{
			BuilderVersion = Prepared->BuilderVersion;
		}
		else
		{
			constexpr auto Kind = ETextureBuildKind::TextureCube;
			auto* Module = ITextureCompressorModule::Get();
			BuilderVersion = Module ? Module->GetBuildVersion(Kind) : 0;
			if (!BuilderVersion) return std::unexpected(TexturePrivate::BuilderError(Module, Kind));
		}
		const bool bHDR = Source.GetKind() == ETextureSourceKind::LongLatCube;
		if (!Source.IsValid() || Source.GetOwner()
			|| (!bHDR && (Source.GetKind() != ETextureSourceKind::TextureCube || Source.GetFormat() != ETextureSourceFormat::RGBA8))
			|| (bHDR && (Source.GetFormat() != ETextureSourceFormat::RGBA32_FLOAT || bSRGB
				|| Source.GetSourceChannelCount() != 4 || Source.HasTransparency())))
			return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
				ETextureBuildStage::Normalize, "TextureCube source is not canonical."});
		auto Definition = TexturePrivate::MakeTextureCubeSessionDefinition({
			.SourceLayout = bHDR ? ETextureCubeBuildSourceLayout::EquirectangularPanorama : ETextureCubeBuildSourceLayout::SixFaces,
			.CanonicalSourceIdentity = Source.GetIdentity(),
			.FaceDimension = bHDR ? FaceDimension : 0, .ExposureEV = bHDR && Exposure != 0.0f ? Exposure : 0.0f,
			.bSRGB = bSRGB, .BuilderVersion = BuilderVersion,
			.TargetPlatform = Platform, .TargetProfile = Profile});
		if (!Definition) return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
			ETextureBuildStage::Normalize, "Invalid TextureCube build definition."});
		return std::move(*Definition);
	}

	auto TexturePrivate::BuildTextureCubeSourceAsync(const FTextureSource& Source, bool bSRGB,
		uint32 FaceDimension, float Exposure, DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion, const FPreparedTextureCubeBuild* Prepared) -> void
	{
		auto Definition = PrepareCubeDefinition(Source, bSRGB, FaceDimension, Exposure,
			GetHostCookPlatform(), ECookTargetProfile::Game, Prepared);
		if (!Definition) return Completion(FailedBuild(std::move(Definition.error().Diagnostic)));
		BuildAsync(std::move(*Definition), MakeTextureCubeInputResolver(Source, Prepared ? &Prepared->CanonicalInput : nullptr),
			Owner, std::move(Completion));
	}
#endif

	auto TexturePrivate::BuildTextureCubeSource(const FTextureSource& Source, bool bSRGB,
		uint32 FaceDimension, float Exposure, ECookTargetPlatform Platform, ECookTargetProfile Profile, bool bPersist,
		const FPreparedTextureCubeBuild* Prepared, DerivedData::FRequestOwner* RequestOwner)
		-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>
	{
#if !DURIN_WITH_EDITOR
		return std::unexpected(FTextureBuildError{ETextureBuildFailure::Unavailable,
			ETextureBuildStage::Module, "TextureCube authoring is unavailable."});
#else
		auto Definition = PrepareCubeDefinition(Source, bSRGB, FaceDimension, Exposure, Platform, Profile, Prepared);
		if (!Definition) return std::unexpected(std::move(Definition.error()));
		auto Built = TexturePrivate::Build(std::move(*Definition),
			MakeTextureCubeInputResolver(Source, Prepared ? &Prepared->CanonicalInput : nullptr),
			TexturePrivate::BuildPolicy(bPersist), RequestOwner);
		if (Built.Ddc.Status != DerivedData::EStatus::Ok) return std::unexpected(GetBuildError(Built));
		return AssembleTextureCubeSharedOutput(*Built.Layout);
#endif
	}

}

#endif
