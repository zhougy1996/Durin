#include "Misc/Build.h"
#if DURIN_WITH_EDITOR
#include "Asset/ResourceBuildDiagnostic.h"
#endif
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
		uint32 FaceDimension, float Exposure, ECookTargetPlatform Platform, ECookTargetProfile Profile)
		-> std::expected<DerivedData::FBuildDefinition, FTextureBuildError>
	{
		auto* Module = ITextureCompressorModule::Get();
		if (!Module) return std::unexpected(FTextureBuildError{ETextureBuildFailure::Unavailable,
			ETextureBuildStage::Module, "The TextureCompressor module is unavailable."});
		const bool bHDR = Source.GetKind() == ETextureSourceKind::LongLatCube;
		if (!Source.IsValid() || Source.GetOwner()
			|| (!bHDR && (Source.GetKind() != ETextureSourceKind::TextureCube || Source.GetFormat() != ETextureSourceFormat::RGBA8))
			|| (bHDR && (Source.GetFormat() != ETextureSourceFormat::RGBA32_FLOAT || bSRGB
				|| Source.GetSourceChannelCount() != 4 || Source.HasTransparency()))
			|| !Module->GetBuildVersion(ETextureBuildKind::TextureCube))
			return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
				ETextureBuildStage::Normalize, "TextureCube source is not canonical."});
		const auto Hash = Source.GetIdentity();
		auto Definition = TexturePrivate::MakeTextureCubeSessionDefinition({
			.SourceLayout = bHDR ? ETextureCubeBuildSourceLayout::EquirectangularPanorama : ETextureCubeBuildSourceLayout::SixFaces,
			.CanonicalSourceIdentity = Hash,
			.FaceDimension = bHDR ? FaceDimension : 0, .ExposureEV = bHDR && Exposure != 0.0f ? Exposure : 0.0f,
			.bSRGB = bSRGB, .BuilderVersion = Module->GetBuildVersion(ETextureBuildKind::TextureCube),
			.TargetPlatform = Platform, .TargetProfile = Profile});
		if (!Definition) return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
			ETextureBuildStage::Normalize, "Invalid TextureCube build definition."});
		return std::move(*Definition);
	}
	static auto ConsumeCubeBuild(const DerivedData::FBuildCompleteParams& Completion,
		ECookTargetPlatform Platform, ECookTargetProfile Profile)
		-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>
	{
		if (Completion.Status == DerivedData::EStatus::Canceled)
			return std::unexpected(FTextureBuildError{ETextureBuildFailure::Canceled, ETextureBuildStage::Build, "Texture build was cancelled."});
		if (Completion.Status == DerivedData::EStatus::Error)
		{
			return std::unexpected(FTextureBuildError{ETextureBuildFailure::BuildFailed, ETextureBuildStage::Build,
				AssetPrivate::GetBuildFailureDiagnostic(Completion, "TextureCube derived-data build failed.")});
		}
		auto Product = TexturePrivate::AssembleTextureCubeSharedOutput(Completion.Output, Platform, Profile);
		if (!Product) return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidBuilderOutput, ETextureBuildStage::Build, std::move(Product.error())});
		return std::move(*Product);
	}
#endif

#if DURIN_WITH_EDITOR
	auto TexturePrivate::BuildTextureCubeSourceAsync(const FTextureSource& Source, bool bSRGB,
		uint32 FaceDimension, float Exposure, DerivedData::IRequestOwner& Owner,
		std::function<bool()> ShouldCancel, std::function<void(DerivedData::EStatus, std::unique_ptr<FTextureCubePlatformData>, std::string)> Completion,
		const FTextureCubeCanonicalBuildInput* PreparedInput) -> void
	{
		if (Owner.IsCanceled() || (ShouldCancel && ShouldCancel()))
		{
			Completion(DerivedData::EStatus::Canceled, {}, {});
			return;
		}
		auto Definition = PrepareCubeDefinition(Source, bSRGB, FaceDimension, Exposure,
			GetHostCookPlatform(), ECookTargetProfile::Game);
		if (!Definition) { Completion(DerivedData::EStatus::Error, {}, std::move(Definition.error().Diagnostic)); return; }
		auto Callback = [Completion](DerivedData::FBuildCompleteParams Result) mutable {
			const auto Status = Result.Status;
			if (Status == DerivedData::EStatus::Canceled)
			{
				Completion(Status, {}, {});
				return;
			}
			std::unique_ptr<FTextureCubePlatformData> Product;
			std::string Diagnostic;
			try
			{
				auto Built = ConsumeCubeBuild(Result, GetHostCookPlatform(), ECookTargetProfile::Game);
				if (Built) Product = std::move(*Built);
				else Diagnostic = std::move(Built.error().Diagnostic);
			}
			catch (...) { Diagnostic = "TextureCube output assembly failed."; }
			const auto FinalStatus = Product ? DerivedData::EStatus::Ok : DerivedData::EStatus::Error;
			Completion(FinalStatus, std::move(Product), std::move(Diagnostic));
		};
		BuildAsync(std::move(*Definition), MakeTextureCubeInputResolver(Source, PreparedInput), Owner,
			std::move(Callback));
	}
#endif

	auto TexturePrivate::BuildTextureCubeSource(const FTextureSource& Source, bool bSRGB,
		uint32 FaceDimension, float Exposure, ECookTargetPlatform Platform, ECookTargetProfile Profile, bool bPersist,
		const FTextureCubeCanonicalBuildInput* PreparedInput, DerivedData::FRequestOwner* RequestOwner)
		-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>
	{
#if !DURIN_WITH_EDITOR
		return std::unexpected(FTextureBuildError{ETextureBuildFailure::Unavailable,
			ETextureBuildStage::Module, "TextureCube authoring is unavailable."});
#else
		auto Definition = PrepareCubeDefinition(Source, bSRGB, FaceDimension, Exposure, Platform, Profile);
		if (!Definition) return std::unexpected(std::move(Definition.error()));
		auto Built = TexturePrivate::Build(std::move(*Definition),
			MakeTextureCubeInputResolver(Source, PreparedInput), bPersist ? DerivedData::EBuildPolicy::Default : DerivedData::EBuildPolicy::Build | DerivedData::EBuildPolicy::CacheQuery, RequestOwner);
		auto& Completion = Built;
		return ConsumeCubeBuild(Completion, Platform, Profile);
#endif
	}

}

#endif
