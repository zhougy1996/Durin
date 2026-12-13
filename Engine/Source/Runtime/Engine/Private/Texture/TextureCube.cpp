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

namespace Durin
{
	namespace
	{
		constexpr std::array<std::string_view, TextureCubeFaceCount> FaceNames = {
			"PositiveX", "NegativeX", "PositiveY", "NegativeY", "PositiveZ", "NegativeZ"};

#if DURIN_WITH_EDITORONLY_DATA
		struct FCubeCacheResult final : FTexturePlatformCacheResult
		{
			std::unique_ptr<FTextureCubePlatformData> Data;
			auto Apply(DTexture& Texture) -> void override
			{
				Cast<DTextureCube>(&Texture)->SetPlatformData(std::move(Data));
				Texture.UpdateResource();
			}
		};
		struct FCubeCacheInput final : FTexturePlatformCacheInput
		{
			explicit FCubeCacheInput(const DTextureCube& Texture)
				: Width(Texture.GetOriginalSourceWidth()), Height(Texture.GetOriginalSourceHeight()),
				FaceDimension(Texture.GetPanoramaFaceDimension()), Exposure(Texture.GetPanoramaExposureEV()),
				bSRGB(Texture.IsSRGB()), Output(Texture.GetOutput())
			{
				Source = Texture.GetSource().CopyTornOff();
				EstimatedBytes = Source.GetDecodedPayloadSize() * 4
					+ static_cast<uint64>(FaceDimension) * FaceDimension * 6 * 32;
			}
			uint32 Width, Height, FaceDimension;
			float Exposure;
			bool bSRGB;
			ETextureCubeOutput Output;
			auto CanBuildSourceDirectly() const -> bool
			{
				return Source.GetKind() == ETextureSourceKind::TextureCube
					|| (Source.GetKind() == ETextureSourceKind::LongLatCube
						&& Output == ETextureCubeOutput::HDR && Source.GetSourceChannelCount() == 4
						&& !Source.HasTransparency() && Source.GetFormat() == ETextureSourceFormat::RGBA32_FLOAT);
			}
			auto Build(ECookTargetPlatform Platform, ECookTargetProfile Profile, DerivedData::FRequestOwner* RequestOwner = nullptr) const -> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>;
			auto Dispatch(DerivedData::IRequestOwner& Owner, std::function<bool()> ShouldCancel,
				std::function<void(DerivedData::EStatus, std::unique_ptr<FTexturePlatformCacheResult>, std::string)> Completion) const -> void override;
		};

		auto MakeTextureCubeBuildRequest(const FCubeCacheInput& Input,
			FTextureCubeBuildRequest& OutRequest, std::string& OutError) -> bool
		{
			const FTextureSource& Source = Input.Source;
			if (Source.GetKind() == ETextureSourceKind::TextureCube)
			{
				FTextureCubeFaceImages Faces = ReadTextureCubeFaces(Source);
				if (!Faces.IsValid()) return false;
				OutRequest.Input = FTextureCubeFacesBuildInput{
					.FaceImages = std::move(Faces),
					.SourceLayout = ETextureCubeSourceLayout::SixFaces,
					.OriginalSourceWidth = Input.Width,
					.OriginalSourceHeight = Input.Height,
					.Settings = {.bSRGB = Input.bSRGB}};
				return true;
			}
			if (Source.GetKind() != ETextureSourceKind::LongLatCube) return false;
			const FTextureSource::FMipData Mips = Source.GetMipData();
			const Image::FImageView View = Mips.GetMipImage(0, 0, 0);
			if (!View.IsValid())
			{
				OutError = "TextureCube panorama source payload could not be loaded.";
				return false;
			}
			const auto& Info = View.GetInfo();
			FTextureCubePanoramaBuildInput Panorama;
			Panorama.Settings = {.FaceDimension = Input.FaceDimension,
				.ExposureEV = Input.Exposure, .Output = Input.Output};
			if (Info.Format == Image::ERawImageFormat::RGBA32F)
			{
				FTextureCubePanoramaFloatImage Image;
				Image.Width = Info.Width;
				Image.Height = Info.Height;
				const size_t PixelCount = static_cast<size_t>(Info.Width) * Info.Height;
				Image.Pixels.resize(PixelCount * 3);
				for (size_t Index = 0; Index < PixelCount; ++Index)
					std::memcpy(Image.Pixels.data() + Index * 3,
						View.GetPixels().data() + Index * 4 * sizeof(float),
						3 * sizeof(float));
				Panorama.Image = std::move(Image);
			}
			else if (Info.Format == Image::ERawImageFormat::RGBA8)
			{
				FTextureCubePanoramaImage Image;
				Image.Width = Info.Width;
				Image.Height = Info.Height;
				Image.SourceChannelCount = Source.GetSourceChannelCount();
				Image.bHasTransparency = Source.HasTransparency();
				Image.Pixels.assign(View.GetPixels().begin(), View.GetPixels().end());
				Panorama.Image = std::move(Image);
			}
			else
			{
				OutError = "TextureCube panorama source format is unsupported by the projection build.";
				return false;
			}
			OutRequest.Input = std::move(Panorama);
			return true;
		}

		auto FCubeCacheInput::Build(ECookTargetPlatform Platform, ECookTargetProfile Profile, DerivedData::FRequestOwner* RequestOwner) const
			-> std::expected<std::unique_ptr<FTextureCubePlatformData>, FTextureBuildError>
		{
			if (CanBuildSourceDirectly())
				return TexturePrivate::BuildTextureCubeSource(Source, bSRGB, FaceDimension, Exposure,
					Platform, Profile, true, nullptr, RequestOwner);
			FTextureCubeBuildRequest Request;
			std::string Error;
			if (!MakeTextureCubeBuildRequest(*this, Request, Error))
				return std::unexpected(FTextureBuildError{ETextureBuildFailure::InvalidInput,
					ETextureBuildStage::Normalize, Error.empty() ? "Invalid cube source payload." : std::move(Error)});
			Request.TargetPlatform = Platform;
			Request.TargetProfile = Profile;
			Request.RequestOwner = RequestOwner;
			auto Built = TexturePrivate::BuildTextureCubeWithDiagnostic(Request);
			if (!Built) return std::unexpected(std::move(Built.error()));
			return std::make_unique<FTextureCubePlatformData>(std::move(Built->PlatformData));
		}

		auto FCubeCacheInput::Dispatch(DerivedData::IRequestOwner& Owner,
			std::function<bool()> ShouldCancel,
			std::function<void(DerivedData::EStatus, std::unique_ptr<FTexturePlatformCacheResult>, std::string)> Completion) const -> void
		{
#if DURIN_WITH_EDITOR
			auto Complete = [Completion](DerivedData::EStatus Status,
				std::unique_ptr<FTextureCubePlatformData> Product, std::string Diagnostic) {
				std::unique_ptr<FTexturePlatformCacheResult> Result;
				try
				{
					if (Status == DerivedData::EStatus::Ok)
					{
						require(Product != nullptr);
						auto Cube = std::make_unique<FCubeCacheResult>();
						Cube->Data = std::move(Product);
						Result = std::move(Cube);
					}
				}
				catch (...)
				{
					Status = DerivedData::EStatus::Error;
					Diagnostic = "TextureCube build output could not be assembled.";
				}
				Completion(Status, std::move(Result), std::move(Diagnostic));
			};
			if (Owner.IsCanceled() || (ShouldCancel && ShouldCancel()))
			{
				Complete(DerivedData::EStatus::Canceled, {}, {});
				return;
			}
			// Existing canonical six-face and HDR panorama identities can query DDC
			// before reading pixels. Noncanonical panorama input still normalizes on the worker.
			if (CanBuildSourceDirectly())
			{
				TexturePrivate::BuildTextureCubeSourceAsync(Source, bSRGB, FaceDimension, Exposure,
					Owner, std::move(ShouldCancel), std::move(Complete));
				return;
			}
			FTextureCubeBuildRequest Request;
			std::string Error;
			if (!MakeTextureCubeBuildRequest(*this, Request, Error))
			{
				Complete(DerivedData::EStatus::Error, {}, Error.empty() ? "Invalid cube source payload." : std::move(Error));
				return;
			}
			auto Prepared = TexturePrivate::PrepareTextureCubeBuild(Request);
			if (!Prepared) { Complete(DerivedData::EStatus::Error, {}, std::move(Prepared.error().Diagnostic)); return; }
			auto& Canonical = Prepared->CanonicalInput;
			TexturePrivate::BuildTextureCubeSourceAsync(Prepared->Source, Canonical.GetSRGB(),
				Canonical.PanoramaFaceDimension, Canonical.PanoramaExposureEV,
				Owner, std::move(ShouldCancel), std::move(Complete), &Canonical);
#else
			Completion(DerivedData::EStatus::Error, {}, "TextureCube authoring is unavailable.");
#endif
		}
#endif

#if DURIN_WITH_EDITORONLY_DATA
		auto ValidateCubeSourceData(const FTextureCubeFaceImages& SourceData, std::string& OutError) -> bool
		{
			if ((SourceData.TransparencyMask & ~0x3fu) != 0
				|| SourceData.SourceChannelCount == 0 || SourceData.SourceChannelCount > 4)
			{
				OutError = "Cube face import metadata is invalid.";
				return false;
			}
			const Image::FImage& Reference = SourceData.Faces[0];
		if (Reference.GetPixels().size() > (512ull * 1024ull * 1024ull) / TextureCubeFaceCount)
		{
			OutError = "Cube face pixels exceed the build input limit.";
			return false;
		}
			for (size_t FaceIndex = 0; FaceIndex < TextureCubeFaceCount; ++FaceIndex)
			{
				const Image::FImage& Face = SourceData.Faces[FaceIndex];
				if (!Face.IsValid() || Face.GetInfo().Format != Image::ERawImageFormat::RGBA8
					|| Face.GetInfo().Depth != 1 || Face.GetInfo().SliceCount != 1
					|| Face.GetInfo().Width > 16384 || Face.GetInfo().Height > 16384
					|| Face.GetInfo().GammaSpace != Image::EImageGammaSpace::Unknown)
				{
					OutError = std::format("{} face source data is invalid.", FaceNames[FaceIndex]);
					return false;
				}
				if (Face.GetInfo().Width != Face.GetInfo().Height)
				{
					OutError = std::format("{} face must be square, but is {}x{}.",
						FaceNames[FaceIndex], Face.GetInfo().Width, Face.GetInfo().Height);
					return false;
				}
				if (Face.GetInfo().Width != Reference.GetInfo().Width || Face.GetInfo().Height != Reference.GetInfo().Height)
				{
					OutError = std::format("{} face dimensions {}x{} do not match PositiveX {}x{}; all faces must be identical.",
						FaceNames[FaceIndex], Face.GetInfo().Width, Face.GetInfo().Height, Reference.GetInfo().Width, Reference.GetInfo().Height);
					return false;
				}
			}
			return true;
		}

#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto FTextureCubeFaceImages::IsValid() const -> bool
	{
		std::string Error;
		return ValidateCubeSourceData(*this, Error);
	}

	auto ReadTextureCubeFaces(const FTextureSource& Source) -> FTextureCubeFaceImages
	{
		FTextureCubeFaceImages Result;
		if (!Source.IsValid() || Source.GetKind() != ETextureSourceKind::TextureCube)
			return Result;
		const FTextureSource::FMipData Mips = Source.GetMipData();
		const Image::FImageView View = Mips.GetMipImage(0, 0, 0);
		if (!View.IsValid() || View.GetInfo().Format != Image::ERawImageFormat::RGBA8
			|| View.GetInfo().SliceCount != TextureCubeFaceCount) return {};
		const uint64 FaceBytes = static_cast<uint64>(Source.GetWidth()) * Source.GetHeight() * 4;
		if (Mips.GetData().GetSize() != FaceBytes * TextureCubeFaceCount) return {};
		for (size_t Index = 0; Index < TextureCubeFaceCount; ++Index)
		{
			auto ImageResult1 = Image::FImage::TryCreate({.Width = Source.GetWidth(), .Height = Source.GetHeight(),
				.Format = Image::ERawImageFormat::RGBA8}, View.GetBuffer().MakeView(Index * FaceBytes, FaceBytes));
			if (!ImageResult1) return {};
			Result.Faces[Index] = std::move(*ImageResult1);
		}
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

	DTextureCube::DTextureCube(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{}

	DTextureCube::~DTextureCube() = default;

	auto DTextureCube::SerializeCooked(FArchive& Ar) -> void
	{
		Super::SerializeCooked(Ar);
		TexturePrivate::SerializeCookedPlatformData(Ar, GetMutableCookedPlatformData(),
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
		check(PlatformData && PlatformData->IsValid());
		return std::make_unique<FTextureCubeResource>(
			TextureReference,
			PlatformData);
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
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto PrepareTextureCubeSource(
		const FTextureCubeFaceImages& Value) -> std::expected<FTextureSource, std::string>
	{
		if (!Value.IsValid())
		{
			return std::unexpected(std::string("TextureCube source data is invalid."));
		}
		FByteBuffer Bytes;
		Bytes.reserve(Value.Faces[0].GetPixels().size() * TextureCubeFaceCount);
		for (const auto& Face : Value.Faces)
			Bytes.insert(Bytes.end(), Face.GetPixels().begin(), Face.GetPixels().end());
		FTextureSource NewSource;
		const FTextureSourceBlock Block{.Width = Value.Faces[0].GetInfo().Width,
			.Height = Value.Faces[0].GetInfo().Width, .NumSlices = TextureCubeFaceCount};
		const FTextureSourceLayer Layer{.Format = ETextureSourceFormat::RGBA8};
		if (!NewSource.InitLayered(ETextureSourceKind::TextureCube,
			std::span(&Block, 1), std::span(&Layer, 1),
			ETextureSourceGammaSpace::Unknown, Bytes,
			Value.SourceChannelCount, Value.TransparencyMask,
			ETextureSourceCompression::Zstd))
		{
			return std::unexpected(std::string("TextureCube source data could not be initialized."));
		}
		return NewSource;
	}

	auto PrepareTextureCubePanoramaSource(Image::FImageView Value,
		uint8 SourceChannelCount, uint8 TransparencyMask) -> std::expected<FTextureSource, std::string>
	{
		FTextureSource NewSource;
		if (!NewSource.InitLongLatCube(Value, SourceChannelCount,
			TransparencyMask, ETextureSourceCompression::Zstd))
		{
			return std::unexpected(std::string("TextureCube panorama source data could not be initialized."));
		}
		return NewSource;
	}

#endif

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
