#include "Misc/Build.h"
#include "Texture/TextureCube.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Texture/TextureCubeBuild.h"
#include "Texture/ITextureCompressorModule.h"

#include "Texture/TextureSource.h"
#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#endif
#include "TextureBuildInternal.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	static auto BuildImportedCube(const FTextureCubeBuildRequest& Request, FTextureSource* OutSource = nullptr)
		-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildOperationError>
	{
#if !DURIN_WITH_EDITOR
		return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::Unavailable});
#else
		constexpr auto Kind = ETextureBuildKind::TextureCube;
		auto* Module = ITextureCompressorModule::Get();
		const uint64 BuilderVersion = Module ? Module->GetBuildVersion(Kind) : 0;
		if (!BuilderVersion) return std::unexpected(TexturePrivate::ReportBuildFailure(TexturePrivate::BuilderError(Module, Kind)));
		const auto Invalid = [](std::string Reason) {
			return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::InvalidInput, std::move(Reason)});
		};
		if (Request.TargetProfile != ECookTargetProfile::Game || !ResolveTargetPlatform(Request.TargetPlatform))
			return Invalid("TextureCube build target is unsupported.");

		const auto* Faces = std::get_if<FTextureCubeFacesBuildInput>(&Request.Input);
		const auto* Panorama = std::get_if<FTextureCubePanoramaBuildInput>(&Request.Input);
		FTextureSource Source;
		if (Panorama)
		{
			if (auto Error = Module->ValidateTextureCubePanorama(*Panorama); !Error.empty())
				return Invalid(std::move(Error));
			if (!Source.InitLongLatCube(Panorama->Image, Panorama->SourceChannelCount, Panorama->bHasTransparency))
				return Invalid("TextureCube panorama source data could not be initialized.");
		}
		else if (!Source.InitCube(Faces->FaceImages.get()))
			return Invalid("TextureCube source data is invalid.");
		const auto Settings = Panorama ? Panorama->Settings : FTextureCubePanoramaBuildSettings{};
		const bool bSRGB = Faces ? Faces->Settings.bSRGB : Settings.Output == ETextureCubeOutput::LDR;
		auto Built = TexturePrivate::BuildTextureCubeSource({Source, bSRGB, Settings.FaceDimension,
			Settings.ExposureEV, Settings.Output, BuilderVersion}, Request.TargetPlatform, Request.TargetProfile,
			Request.bPersistDerivedData, Request.RequestOwner);
		if (!Built) return std::unexpected(TexturePrivate::ReportBuildFailure(Built.error()));
		if (OutSource) *OutSource = std::move(Source);
		return std::move(*Built);
#endif
	}

	auto BuildTextureCubeDetached(const FTextureCubeBuildRequest& Request)
		-> std::expected<FTextureCubePlatformData, FTextureBuildOperationError>
	{
		auto Product = BuildImportedCube(Request);
		if (!Product) return std::unexpected(std::move(Product.error()));
		return std::move(**Product);
	}

	auto DTextureCube::CachePlatformData(const FTextureCubeBuildRequest& Request,
		const FTextureBuildApplicationContext& Context) -> std::expected<void, FTextureBuildOperationError>
	{
		CheckGameThread();
		if (IsPendingKill()) return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::Unavailable});
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::Unavailable});
		FTextureSource Source;
		auto Product = BuildImportedCube(Request, &Source);
		if (!Product) return std::unexpected(std::move(Product.error()));
		SetSource(std::move(Source));
		if (const auto* Faces = std::get_if<FTextureCubeFacesBuildInput>(&Request.Input))
			SetBuildSettings(ETextureCubeSourceLayout::SixFaces, 0, 0.0f,
				GetSource().GetWidth(), GetSource().GetHeight(), Faces->Settings.bSRGB);
		else
		{
			const auto& Settings = std::get<FTextureCubePanoramaBuildInput>(Request.Input).Settings;
			SetBuildSettings(ETextureCubeSourceLayout::EquirectangularPanorama, Settings.FaceDimension, Settings.ExposureEV,
				GetSource().GetWidth(), GetSource().GetHeight(), Settings.Output == ETextureCubeOutput::LDR, Settings.Output);
		}
		SetPlatformData(std::move(*Product));
		UpdateResource();
		if (Context.bMarkPackageDirty) MarkPackageDirty();
		return {};
	}
}

#endif
