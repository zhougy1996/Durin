#include "Texture/TextureCube.h"
#include "Asset/Cook.h"
#include "Logging/LogMacros.h"
#include "Texture/TextureCookedData.h"

#include "DObject/Package.h"

#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DynamicRHI.h"
#include "Hash/XxHash.h"
#include "Misc/Paths.h"
#include "Serialization/Archive.h"
#include "Texture/TextureCubeBuild.h"
#include "TextureBuildInternal.h"
#include "Texture/TextureCubeRenderResource.h"
#include "Texture/TextureDerivedData.h"
#include "Threading/RunnableThread.h"
#include "Texture/TexturePlatformCache.h"
#if DURIN_WITH_EDITOR
#include "TexturePlatformSharedOutput.h"
#endif

namespace Durin
{
	namespace
	{
#if DURIN_WITH_EDITORONLY_DATA
		struct FCubeCacheInput final : FTexturePlatformCacheInput
		{
			explicit FCubeCacheInput(const DTextureCube& Texture)
				: FaceDimension(Texture.GetPanoramaFaceDimension()), Exposure(Texture.GetPanoramaExposureEV()),
				bSRGB(Texture.IsSRGB()), Output(Texture.GetOutput())
			{
				Source = Texture.GetSource().CopyTornOff();
				EstimatedBytes = Source.GetDecodedPayloadSize() * 4
					+ static_cast<uint64>(FaceDimension) * FaceDimension * 6 * 32;
			}
			uint32 FaceDimension;
			float Exposure;
			bool bSRGB;
			ETextureCubeOutput Output;
			auto BuildSource() const -> TexturePrivate::FCubeBuildSource
			{
				return {Source, bSRGB, FaceDimension, Exposure, Output};
			}
			auto Build(ECookTargetPlatform Platform, ECookTargetProfile Profile, DerivedData::FRequestOwner* RequestOwner = nullptr) const
				-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>;
#if DURIN_WITH_EDITOR
			auto Dispatch(DerivedData::IRequestOwner& Owner,
				TexturePrivate::FTextureBuildCompletion::FCallback Completion) const -> void override;

			auto Assemble(const TexturePrivate::FTextureLayout& Layout) const -> FApplyTexturePlatformData override
			{
				return [Data = TexturePrivate::AssembleTextureCubeSharedOutput(Layout)](DTexture& Texture) mutable {
					Cast<DTextureCube>(&Texture)->SetPlatformData(std::move(Data));
				};
			}
#endif
		};

		auto FCubeCacheInput::Build(ECookTargetPlatform Platform, ECookTargetProfile Profile, DerivedData::FRequestOwner* RequestOwner) const
			-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>
		{
			return TexturePrivate::BuildTextureCubeSource(BuildSource(), Platform, Profile, true, RequestOwner);
		}

#if DURIN_WITH_EDITOR
		auto FCubeCacheInput::Dispatch(DerivedData::IRequestOwner& Owner,
			TexturePrivate::FTextureBuildCompletion::FCallback Completion) const -> void
		{
			TexturePrivate::BuildTextureCubeSourceAsync(BuildSource(), Owner, std::move(Completion));
		}
#endif
#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto ReadTextureCubeFaces(const FTextureSource& Source) -> FTextureCubeFaceImages
	{
		FTextureCubeFaceImages Result;
		if (!Source.IsValid() || Source.GetKind() != ETextureSourceKind::TextureCube)
			return Result;
		const FTextureSource::FMipData Mips = Source.GetMipData();
		if (Source.GetFormat() != ETextureSourceFormat::RGBA8 || Source.GetWidth() != Source.GetHeight()
			|| Source.GetBlocks().size() != 1 || Source.GetLayers().size() != 1
			|| Source.GetBlocks().front().NumSlices != TextureCubeFaceCount || Source.GetDepth() != 1) return {};
		for (uint32 Level = 0; Level < Source.GetLayers().front().NumMips; ++Level)
			if (!Result.AppendLevel(std::max(1u, Source.GetWidth() >> std::min(Level, 31u)), Mips.GetMipData(0, 0, Level))) return {};
		Result.SourceChannelCount = Source.GetSourceChannelCount();
		Result.TransparencyMask = Source.GetTransparencyMask();
		return Result.IsValid() ? std::move(Result) : FTextureCubeFaceImages{};
	}

#endif

	auto FTextureCubePlatformData::IsValid() const -> bool
	{
		if (PixelFormat == EPixelFormat::Unknown) return false;
		const FTexturePlatformData& Reference = Faces[0];
		if (!Reference.IsValid() || Reference.PixelFormat != PixelFormat || Reference.Mips.front().Width != Reference.Mips.front().Height)
			return false;
		for (const FTexturePlatformData& Face : Faces)
		{
			if (!Face.IsValid() || Face.PixelFormat != PixelFormat || Face.Mips.size() != Reference.Mips.size()) return false;
			for (size_t MipIndex = 0; MipIndex < Face.Mips.size(); ++MipIndex)
			{
				if (Face.Mips[MipIndex].Width != Reference.Mips[MipIndex].Width
					|| Face.Mips[MipIndex].Height != Reference.Mips[MipIndex].Height
					|| Face.Mips[MipIndex].RowPitch != Reference.Mips[MipIndex].RowPitch) return false;
			}
		}
		return true;
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DTextureCube::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const -> void
	{
		Super::GetAssetRegistryTags(Context);
		const bool bPanorama = SourceLayout == ETextureCubeSourceLayout::EquirectangularPanorama;
		Context.AddTag("SourceLayout", bPanorama ? "EquirectangularPanorama" : "SixFaces");
		if (OriginalSourceWidth && OriginalSourceHeight)
			Context.AddTag("SourceSize", std::format("{}x{}", OriginalSourceWidth, OriginalSourceHeight));
		Context.AddTag("Output", Output == ETextureCubeOutput::HDR ? "HDR" : "LDR");
		if (bPanorama)
		{
			Context.AddTag("PanoramaFaceDimension", std::to_string(PanoramaFaceDimension));
			Context.AddTag("PanoramaExposureEV", std::format("{}", PanoramaExposureEV));
		}
	}
#endif

	DTextureCube::DTextureCube(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{}

	DTextureCube::~DTextureCube() = default;

	auto DTextureCube::SerializeCooked(FStructuredArchive::FRecord& Record) -> void
	{
		Super::SerializeCooked(Record);
		TexturePrivate::SerializeCookedPlatformData(Record, GetMutableCookedPlatformData(),
			*this, FName("Durin::DTextureCube"), "TextureCube");
	}

	auto DTextureCube::GetSizeX() const -> uint32
	{
		if (PlatformData && !PlatformData->Faces[0].Mips.empty())
			return PlatformData->Faces[0].Mips[0].Width;
		return 0;
	}

	auto DTextureCube::GetNumMips() const -> uint32
	{
		return PlatformData && PlatformData->IsValid()
			? static_cast<uint32>(PlatformData->Faces[0].Mips.size()) : 0;
	}

	auto DTextureCube::GetPixelFormat() const -> EPixelFormat
	{
		return PlatformData && PlatformData->IsValid() ? PlatformData->PixelFormat : EPixelFormat::Unknown;
	}

	auto DTextureCube::SetPlatformData(
		std::unique_ptr<FTextureCubePlatformData> Data) -> void
	{
		CheckGameThread();
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return;
		InvalidateRenderResource();
		PlatformData = std::move(Data);
	}

	auto DTextureCube::CreateResource(
		FTextureReference* TextureReference)
		-> std::unique_ptr<FTextureResource>
	{
		if (!HasPlatformData())
			return std::make_unique<FTextureCubeResource>(TextureReference, FTextureCubeResource::GetDefaultResource());
		return std::make_unique<FTextureCubeResource>(
			TextureReference,
			PlatformData, *this);
	}


#if DURIN_WITH_EDITORONLY_DATA
	auto DTextureCube::PrepareCookedPlatformData(FCookedPlatformData& Preparation) const -> void
	{
		FCubeCacheInput Input(*this);
		if (!Preparation.ReserveWorkingSet(std::max<uint64>(1, Input.EstimatedBytes))) return;
		TexturePrivate::StartTextureCook(Preparation, [Input = std::move(Input), Platform = Preparation.GetTargetPlatform(),
			Profile = Preparation.GetTargetProfile()](const FAssetBuildTaskContext& Control) -> std::expected<FTextureCubePlatformData, std::string> {
			auto Built = Input.Build(Platform, Profile, Control.RequestOwner);
			if (!Built) return std::unexpected(std::move(Built.error().Diagnostic));
			return std::move(**Built);
		});
	}
#endif

	auto DTextureCube::BuildPlatformDataForLoad(bool bAsyncCache) -> void
	{
#if DURIN_WITH_EDITORONLY_DATA
		if (bAsyncCache)
		{
			if (!SubmitTexturePlatformCache(*this, std::make_shared<FCubeCacheInput>(*this)))
				DURIN_ERROR("PostLoad '{}': TextureCube cache admission failed.", GetObjectPath());
			else InitPendingResource();
			return;
		}
		BlockOnAnyAsyncBuild();
		auto Built = FCubeCacheInput(*this).Build(GetHostCookPlatform(), ECookTargetProfile::Game);
		if (!Built) { (void)TexturePrivate::ReportBuildFailure(Built.error()); return; }
		SetPlatformData(std::move(*Built));
		UpdateResource();
#else
		DURIN_ERROR("PostLoad '{}': authored TextureCube builds require editor-only data support.", GetObjectPath());
#endif
	}

	auto DTextureCube::LoadCookedPlatformData(bool bAsync) -> void
	{
		TexturePrivate::LoadCookedPlatformData<FTextureCubePlatformData>(*this, bAsync);
		if (CookedLoad) InitPendingResource();
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DTextureCube::SetBuildSettings(
		ETextureCubeSourceLayout InSourceLayout,
		uint32 InPanoramaFaceDimension,
		float InPanoramaExposureEV,
		uint32 InOriginalSourceWidth,
		uint32 InOriginalSourceHeight,
		bool bInSRGB, ETextureCubeOutput InOutput) -> void
	{
		CheckGameThread();
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return;
		SourceLayout = InSourceLayout;
		PanoramaFaceDimension = InPanoramaFaceDimension;
		PanoramaExposureEV = InPanoramaExposureEV;
		OriginalSourceWidth = InOriginalSourceWidth;
		OriginalSourceHeight = InOriginalSourceHeight;
		bSRGB = bInSRGB;
		Output = InOutput;
		InvalidateAuthoredBuild();
	}
#endif
}
