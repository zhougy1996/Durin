#include "Misc/Build.h"
#include "Asset/Cook.h"
#include "Texture/VolumeTexture.h"
#include "Logging/LogMacros.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Texture/VolumeTextureBuild.h"
#include "TextureCookedData.h"
#include "Texture/ITextureCompressorModule.h"

#include "Texture/TextureDerivedData.h"
#include "TextureDerivedDataBuild.h"
#include "TexturePlatformSharedOutput.h"
#include "TextureDerivedDataKey.h"
#include "TextureBuildInternal.h"
#include "TexturePlatformCache.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
#if DURIN_WITH_EDITOR

	auto TexturePrivate::PrepareVolumeDefinition(const FVolumeTextureBuildRequest& Request)
		-> std::expected<DerivedData::FBuildDefinition, FTextureBuildError>
	{
		constexpr auto Kind = ETextureBuildKind::VolumeTexture;
		auto* Module = ITextureCompressorModule::Get();
		const uint64 BuilderVersion = Module ? Module->GetBuildVersion(Kind) : 0;
		if (!BuilderVersion) return std::unexpected(TexturePrivate::BuilderError(Module, Kind));
		const auto& Source = Request.Source;
		if (!Source.IsValid() || Source.GetOwner() || Source.GetKind() != ETextureSourceKind::Volume
			|| !HasCanonicalLevels(Source) || Source.GetNumSlices() != 1 || Source.GetGammaSpace() == ETextureSourceGammaSpace::SRGB
			|| Source.GetFormat() != ToTextureSourceFormat(Request.Settings.OutputFormat) || Request.Settings.MipFilter != EVolumeTextureMipFilter::Box)
			return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
				ETextureBuildStage::Normalize, "VolumeTexture source or settings are invalid."});
		auto Definition = MakeVolumeTextureSessionDefinition({
			.Width = Source.GetWidth(), .Height = Source.GetHeight(), .Depth = Source.GetDepth(),
			.Settings = Request.Settings, .BuilderVersion = BuilderVersion,
			.TargetPlatform = Request.TargetPlatform, .TargetProfile = Request.TargetProfile});
		if (!Definition) return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
			ETextureBuildStage::Normalize, "Invalid VolumeTexture build definition."});
		return std::move(*Definition);
	}

#endif

	static auto BuildVolumeTextureWithDiagnostic(const FVolumeTextureBuildRequest& Request)
		-> std::expected<std::unique_ptr<FVolumeTexturePlatformData>, FTextureBuildError>
	{
#if !DURIN_WITH_EDITOR
		return std::unexpected(FTextureBuildError{ETextureBuildFailure::Unavailable, ETextureBuildStage::Module,
			"VolumeTexture authored build orchestration is unavailable outside editor builds."});
#else
		auto Definition = TexturePrivate::PrepareVolumeDefinition(Request);
		if (!Definition) return std::unexpected(std::move(Definition.error()));
		auto Completion = TexturePrivate::Build(std::move(*Definition),
			TexturePrivate::MakeVolumeTextureInputResolver(Request.Source), TexturePrivate::BuildPolicy(Request.bPersistDerivedData), Request.RequestOwner);
		if (Completion.Ddc.Status != DerivedData::EStatus::Ok) return std::unexpected(TexturePrivate::GetBuildError(Completion));
		return TexturePrivate::AssembleVolumeTextureSharedOutput(*Completion.Layout);
#endif
	}

	namespace
	{
		struct FVolumeCacheInput final : FTexturePlatformCacheInput
		{
			explicit FVolumeCacheInput(const DVolumeTexture& Texture)
				: Settings(Texture.GetBuildSettings())
			{
				Source = Texture.GetSource().CopyTornOff();
				EstimatedBytes = Source.GetDecodedPayloadSize() * 4;
			}
			FVolumeTextureBuildSettings Settings;
#if DURIN_WITH_EDITOR
			auto Dispatch(DerivedData::IRequestOwner& Owner,
				TexturePrivate::FTextureBuildCompletion::FCallback Completion) const -> void override
			{
				auto Definition = TexturePrivate::PrepareVolumeDefinition({.Source = Source, .Settings = Settings});
				if (!Definition) return Completion(TexturePrivate::FailedBuild(std::move(Definition.error().Diagnostic)));
				TexturePrivate::BuildAsync(std::move(*Definition),
					TexturePrivate::MakeVolumeTextureInputResolver(Source), Owner, std::move(Completion));
			}

			auto Assemble(const TexturePrivate::FTextureLayout& Layout) const -> FApplyTexturePlatformData override
			{
				return [Data = TexturePrivate::AssembleVolumeTextureSharedOutput(Layout)](DTexture& Texture) mutable {
					Cast<DVolumeTexture>(&Texture)->SetPlatformData(std::move(Data));
				};
			}
#endif
		};
	}

	auto BuildVolumeTextureDetached(const FVolumeTextureBuildRequest& Request)
		-> std::expected<FVolumeTexturePlatformData, FTextureBuildOperationError>
	{
		auto Result = BuildVolumeTextureWithDiagnostic(Request);
		if (!Result) return std::unexpected(TexturePrivate::ReportBuildFailure(Result.error()));
		return std::move(**Result);
	}

	auto DVolumeTexture::PrepareCookedPlatformData(FCookedPlatformData& Preparation) const -> void
	{
		if (!Preparation.ReserveWorkingSet(std::max<uint64>(1, GetSource().GetDecodedPayloadSize() * 4))) return;
		FVolumeTextureBuildRequest Request{.Source = GetSource().CopyTornOff(), .Settings = GetBuildSettings(),
			.TargetPlatform = Preparation.GetTargetPlatform(), .TargetProfile = Preparation.GetTargetProfile()};
		TexturePrivate::StartTextureCook(Preparation, [Request = std::move(Request)](const FAssetBuildTaskContext& Control) mutable
			-> std::expected<FVolumeTexturePlatformData, std::string> {
			Request.RequestOwner = Control.RequestOwner;
			auto Built = BuildVolumeTextureWithDiagnostic(Request);
			if (!Built) return std::unexpected(std::move(Built.error().Diagnostic));
			return std::move(**Built);
		});
	}

	auto DVolumeTexture::CachePlatformData(const FVolumeTextureBuildRequest& Request, const FTextureBuildApplicationContext& Context) -> std::expected<void, FTextureBuildOperationError>
	{
		CheckGameThread();
		if (IsPendingKill())
			return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::Unavailable});
		BlockOnAnyAsyncBuild();
		if (IsPendingKill())
			return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::Unavailable});
		auto Result = BuildVolumeTextureWithDiagnostic(Request);
		if (!Result) return std::unexpected(TexturePrivate::ReportBuildFailure(Result.error()));
		// The build boundary has already validated these value contracts.
		check(Request.Source.IsValid());
		check(*Result && (*Result)->IsValid());
		SetSource(Request.Source.CopyTornOff());
		SetBuildSettings(Request.Settings);
		SetPlatformData(std::move(*Result));
		UpdateResource();
		if (Context.bMarkPackageDirty) MarkPackageDirty();
		return {};
	}
}

#endif

namespace Durin
{
	auto DVolumeTexture::BuildPlatformDataForLoad(bool bAsyncCache) -> void
	{
#if DURIN_WITH_EDITORONLY_DATA
		if (bAsyncCache)
		{
			if (!SubmitTexturePlatformCache(*this, std::make_shared<FVolumeCacheInput>(*this)))
				DURIN_ERROR("PostLoad '{}': VolumeTexture cache admission failed.", GetObjectPath());
			return;
		}
		BlockOnAnyAsyncBuild();
		auto Result = BuildVolumeTextureWithDiagnostic({.Source = GetSource().CopyTornOff(), .Settings = BuildSettings});
		if (!Result) { (void)TexturePrivate::ReportBuildFailure(Result.error()); return; }
		SetPlatformData(std::move(*Result));
		UpdateResource();
#else
		DURIN_ERROR("PostLoad '{}': authored VolumeTexture builds require editor-only data support.", GetObjectPath());
#endif
	}
}
