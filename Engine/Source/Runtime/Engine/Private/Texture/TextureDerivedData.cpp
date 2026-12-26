#include "Texture/TextureDerivedData.h"
#include "TexturePlatformFormat.h"
#include "TextureDerivedDataKey.h"

#include "Serialization/Archive.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureCubeBuildTypes.h"
#include "Texture/TexturePayloadContainer.h"

#if DURIN_WITH_EDITOR
#include "TextureDerivedDataBuild.h"
#include "Texture2DSourceFormats.h"
#include "TargetPlatform.h"
#endif

namespace Durin
{
	namespace
	{
#if DURIN_WITH_EDITORONLY_DATA
		auto InvalidBuildKey(FArchiveFailure* OutFailure,
			EArchiveFailureCode Code, std::string_view Message) -> bool
		{
			if (OutFailure) *OutFailure = {.Code = Code, .Message = std::string(Message)};
			return false;
		}

		auto IsSupportedTarget(ECookTargetPlatform Platform, ECookTargetProfile Profile) -> bool
		{
			const auto Target = ResolveTargetPlatform(Platform);
			return Target && !GetTargetProfileName(Profile).empty();
		}

#endif

		auto IsCompleteMipChain(const FTexturePlatformData& PlatformData) -> bool
		{
			return PlatformData.IsValid()
				&& PlatformData.Mips.size() <= MaximumTextureMipCount
				&& PlatformData.Mips.front().Width <= MaximumTexture2DDimension
				&& PlatformData.Mips.front().Height <= MaximumTexture2DDimension
				&& PlatformData.Mips.back().Width == 1
				&& PlatformData.Mips.back().Height == 1;
		}

		auto IsCompleteCubeMipChain(const FTextureCubePlatformData& PlatformData) -> bool
		{
			if (!PlatformData.IsValid()) return false;
			const FTexturePlatformData& Reference = PlatformData.Faces[0];
			if (Reference.Mips.size() > MaximumTextureMipCount
				|| Reference.Mips.front().Width > MaximumTextureCubeDimension
				|| Reference.Mips.front().Height > MaximumTextureCubeDimension
				|| Reference.Mips.back().Width != 1
				|| Reference.Mips.back().Height != 1) return false;
			for (const FTexturePlatformData& Face : PlatformData.Faces)
			{
				for (size_t MipIndex = 0; MipIndex < Face.Mips.size(); ++MipIndex)
				{
					const FTexture2DMipData& Mip = Face.Mips[MipIndex];
					if (!Mip.IsValid(PlatformData.PixelFormat)) return false;
					if (MipIndex > 0)
					{
						const FTexture2DMipData& Previous = Face.Mips[MipIndex - 1];
						if (Mip.Width != std::max(Previous.Width / 2, 1u)
							|| Mip.Height != std::max(Previous.Height / 2, 1u)) return false;
					}
				}
			}
			return true;
		}

	}

#if DURIN_WITH_EDITORONLY_DATA
	auto FTexture2DBuildKeyInput::IsValid(FArchiveFailure* OutFailure) const -> bool
	{
		if (OutFailure) *OutFailure = {};
		if (!BuilderVersion
			|| !IsSupportedTarget(TargetPlatform, TargetProfile)
			|| !IsValidTextureUsage(Usage)
			|| !IsValidTextureCompressionQuality(CompressionQuality)
			|| !IsValidTextureAlphaMipMode(AlphaMipMode)
			|| !IsValidTextureAlphaCoverageThreshold(AlphaCoverageThreshold))
		{
			return InvalidBuildKey(OutFailure, EArchiveFailureCode::InvalidData,
				"Texture2D derived-data key input is invalid.");
		}
		return true;
	}

	auto FTextureCubeBuildKeyInput::IsValid(FArchiveFailure* OutFailure) const -> bool
	{
		if (OutFailure) *OutFailure = {};

		if (!BuilderVersion
			|| !IsSupportedTarget(TargetPlatform, TargetProfile))
		{
			return InvalidBuildKey(OutFailure, EArchiveFailureCode::InvalidData,
				"TextureCube derived-data target is unsupported.");
		}
		if (!std::isfinite(ExposureEV)
			|| std::bit_cast<uint32>(ExposureEV) == 0x80000000u
			|| ExposureEV < MinimumTextureCubePanoramaExposureEV || ExposureEV > MaximumTextureCubePanoramaExposureEV)
		{
			return InvalidBuildKey(OutFailure, EArchiveFailureCode::InvalidData,
				"TextureCube panorama exposure is not canonical.");
		}
		const bool Panorama = SourceLayout == ETextureCubeBuildSourceLayout::EquirectangularPanorama;
		const bool Float = SourceFormat == ETextureSourceFormat::RGBA32_FLOAT;
		const bool HDR = Output == ETextureCubeOutput::HDR;
		if ((!Float && SourceFormat != ETextureSourceFormat::RGBA8)
			|| (!HDR && Output != ETextureCubeOutput::LDR)
			|| (!Panorama && (SourceLayout != ETextureCubeBuildSourceLayout::SixFaces || Float || HDR || FaceDimension || ExposureEV != 0))
			|| (Panorama && (bSRGB == HDR || (HDR && !Float) || (!Float && ExposureEV != 0))))
			return InvalidBuildKey(OutFailure, EArchiveFailureCode::InvalidData, "Invalid cube source and output combination.");
		if (FaceDimension > (HDR ? 512u : MaximumProjectedTextureCubeFaceDimension))
			return InvalidBuildKey(OutFailure, EArchiveFailureCode::LimitExceeded, "Cube face dimension exceeds the output limit.");
		return true;
	}

	auto FVolumeTextureBuildKeyInput::IsValid(FArchiveFailure* OutFailure) const -> bool
	{
		if (OutFailure) *OutFailure = {};
		if (!BuilderVersion
			|| Width == 0 || Height == 0 || Depth == 0
			|| Width > MaximumVolumeTextureDimension
			|| Height > MaximumVolumeTextureDimension
			|| Depth > MaximumVolumeTextureDimension
			|| SourcePayloadSchemaVersion != VolumeTextureSourcePayloadSchemaVersion
			|| !IsSupportedTarget(TargetPlatform, TargetProfile))
		{
			return InvalidBuildKey(OutFailure, EArchiveFailureCode::InvalidData,
				"Volume texture derived-data key input is invalid.");
		}
		return true;
	}

#if DURIN_WITH_EDITOR
	namespace TexturePrivate
	{
		namespace
		{
			constexpr char TextureSourceIdentityScheme[] = "TextureSource";
			constexpr auto TextureSourceRepresentationVersion(ETextureSourceKind Kind) -> uint32
			{
				return Kind == ETextureSourceKind::Texture2D ? 1u : 2u;
			}

			auto GetTextureSourceRepresentation(ETextureSourceKind Kind, ETextureSourceFormat Format) -> std::string_view
			{
				switch (Kind)
				{
				case ETextureSourceKind::Texture2D:
					if (Format == ETextureSourceFormat::Invalid) Format = ETextureSourceFormat::RGBA8;
					for (const auto& Entry : Texture2DSourceFormats)
						if (Entry.Source == Format) return Entry.Representation;
					return {};
				case ETextureSourceKind::TextureCube: return "Cube.RGBA8";
				case ETextureSourceKind::LongLatCube:
					if (Format == ETextureSourceFormat::RGBA8) return "Panorama.RGBA8";
					if (Format == ETextureSourceFormat::RGBA32_FLOAT) return "Panorama.RGBA32F";
					return {};
				case ETextureSourceKind::Volume: return "Volume.Voxels";
				default: return {};
				}
			}
		}

		auto MakeTextureSourceInputReference(FXxHash128 SourceIdentity, ETextureSourceKind Kind, ETextureSourceFormat Format)
			-> DerivedData::FBuildInputReference
		{
			const auto Representation = GetTextureSourceRepresentation(Kind, Format);
			if (Representation.empty()) return {};
			return {"Source", SourceIdentity, TextureSourceIdentityScheme, TextureSourceSchemaVersion,
				std::string(Representation), TextureSourceRepresentationVersion(Kind)};
		}

		auto MatchesTextureSourceInputFormat(const DerivedData::FBuildInputReference& Input, ETextureSourceKind Kind, ETextureSourceFormat Format) -> bool
		{
			const auto Representation = GetTextureSourceRepresentation(Kind, Format);
			return !Representation.empty() && Input.IdentityScheme == TextureSourceIdentityScheme
				&& Input.IdentityVersion == TextureSourceSchemaVersion && Input.Representation == Representation
				&& Input.RepresentationVersion == TextureSourceRepresentationVersion(Kind);
		}
	}

	auto GetTextureBuildDescriptor(ETextureBuildKind TextureKind) -> DerivedData::FBuildFunctionDescriptor
	{
		using namespace DerivedData;
		switch (TextureKind)
		{
		case ETextureBuildKind::Texture2D:
			return {"Durin.Texture2D", Texture2DBuildFunctionVersion, 2,
				"Texture2D.Output", Texture2DOutputSchemaVersion, FCacheBucket::FromString(Texture2DCacheBucket)};
		case ETextureBuildKind::TextureCube:
			return {"Durin.TextureCube", TextureCubeBuildFunctionVersion, 4,
				"TextureCube.Output", TextureBuildOutputSchemaVersion, FCacheBucket::FromString(TextureCubeCacheBucket)};
		case ETextureBuildKind::VolumeTexture:
			return {"Durin.VolumeTexture", VolumeTextureBuildFunctionVersion, 2,
				"VolumeTexture.Output", TextureBuildOutputSchemaVersion, FCacheBucket::FromString(VolumeTextureCacheBucket)};
		}
		return {};
	}

#endif
#endif

	auto FTexturePlatformData::Serialize(FArchive& Ar) -> void
	{
		TexturePayloadContainer::FTargetContext Context;
		if (!TexturePayloadContainer::ResolveContext(Ar, Context)) return;
		auto Reject = [&](EArchiveFailureCode Code, std::string_view Message) { Ar.Fail(Code, Message); };
		if (Ar.IsError()) return;
		TexturePayloadContainer::FDescriptor Descriptor{
			.TargetPlatform = Context.TargetPlatform,
			.TargetProfile = Context.TargetProfile, .Dimension = ETexturePayloadDimension::Texture2D,
			.SliceCount = 1};
		std::vector<TexturePayloadContainer::FPayloadRecord> Records;
		if (Ar.IsSaving())
		{
			if (!IsCompleteMipChain(*this))
				return Reject(EArchiveFailureCode::InvalidData, "Texture2D payload requires complete bounded mip chains.");
			if (!TexturePrivate::ToTexture2DStableFormat(PixelFormat, Descriptor.StableFormat))
				return Reject(EArchiveFailureCode::UnsupportedType, "Texture pixel format has no stable identifier.");
			Descriptor.MipCount = static_cast<uint32>(Mips.size());
			Records.reserve(Mips.size());
			for (uint32 MipIndex = 0; MipIndex < Mips.size(); ++MipIndex)
			{
				const FTexture2DMipData& Mip = Mips[MipIndex];
				Records.push_back({
					.Record = {
						.Coordinate = 0,
						.MipIndex = MipIndex,
						.Width = Mip.Width,
						.Height = Mip.Height,
						.RowPitch = Mip.RowPitch},
					.Data = FByteView(Mip.Pixels)});
			}
		}
		TexturePayloadContainer::Serialize(Ar, Descriptor, Records);
		if (Ar.IsError() || Ar.IsSaving()) return;
		if (Descriptor.Dimension != ETexturePayloadDimension::Texture2D)
			return Reject(EArchiveFailureCode::InvalidData, "Texture2D payload dimension is invalid.");
		EPixelFormat PixelFormat = EPixelFormat::Unknown;
		if (!TexturePrivate::FromTexture2DStableFormat(static_cast<uint32>(Descriptor.StableFormat), PixelFormat))
			return Reject(EArchiveFailureCode::UnsupportedType,
				"Texture payload pixel format identifier is unsupported.");

		Mips.clear();
		this->PixelFormat = PixelFormat;
		Mips.reserve(Descriptor.MipCount);
		for (uint32 MipIndex = 0; MipIndex < Descriptor.MipCount; ++MipIndex)
		{
			const TexturePayloadContainer::FRecord& Record = Records[MipIndex].Record;
			if (Record.Coordinate != 0 || Record.MipIndex != MipIndex || Record.LayerPitch != 0
				|| Record.Width == 0 || Record.Height == 0
				|| Record.Width > MaximumTexture2DDimension
				|| Record.Height > MaximumTexture2DDimension)
				return Reject(EArchiveFailureCode::InvalidData,
					"Texture payload subresource identity or dimensions are invalid.");
			if (MipIndex > 0)
			{
				const FTexture2DMipData& PreviousMip = Mips.back();
				if (Record.Width != std::max(PreviousMip.Width / 2, 1u)
					|| Record.Height != std::max(PreviousMip.Height / 2, 1u))
					return Reject(EArchiveFailureCode::InvalidData,
						"Texture payload mip dimensions are not a complete progression.");
			}
			const FPixelFormatLayout Layout = GetPixelFormatLayout(
				PixelFormat, Record.Width, Record.Height);
			if (Record.RowPitch != Layout.RowPitch || Record.ByteCount != Layout.DataSize)
				return Reject(EArchiveFailureCode::InvalidData,
					"Texture payload subresource layout does not match its format.");

			FTexture2DMipData& Mip = Mips.emplace_back();
			Mip.Width = Record.Width;
			Mip.Height = Record.Height;
			Mip.RowPitch = Record.RowPitch;
			const FByteView Data = Records[MipIndex].Data;
			Mip.Pixels = FSharedByteBuffer::Copy(Data);
		}
		if (!IsCompleteMipChain(*this))
			return Reject(EArchiveFailureCode::InvalidData,
				"Texture payload mip chain is incomplete or invalid.");
	}


	auto FTextureCubePlatformData::Serialize(FArchive& Ar) -> void
	{
		TexturePayloadContainer::FTargetContext Context;
		if (!TexturePayloadContainer::ResolveContext(Ar, Context)) return;
		auto Reject = [&](EArchiveFailureCode Code, std::string_view Message) { Ar.Fail(Code, Message); };
		if (Ar.IsError()) return;
		TexturePayloadContainer::FDescriptor Descriptor{
			.TargetPlatform = Context.TargetPlatform,
			.TargetProfile = Context.TargetProfile, .Dimension = ETexturePayloadDimension::TextureCube,
			.SliceCount = TextureCubeFaceCount};
		std::vector<TexturePayloadContainer::FPayloadRecord> Records;
		if (Ar.IsSaving())
		{
			if (!IsCompleteCubeMipChain(*this))
				return Reject(EArchiveFailureCode::InvalidData, "TextureCube payload requires complete bounded mip chains.");
			if (!TexturePrivate::ToStablePixelFormat(PixelFormat, Descriptor.StableFormat))
				return Reject(EArchiveFailureCode::UnsupportedType, "Texture pixel format has no stable identifier.");
			Descriptor.MipCount = static_cast<uint32>(Faces[0].Mips.size());
			const uint32 MipCount = static_cast<uint32>(Faces[0].Mips.size());
			const uint32 RecordCount = static_cast<uint32>(TextureCubeFaceCount) * MipCount;
			Records.reserve(RecordCount);
			for (uint32 Slice = 0; Slice < TextureCubeFaceCount; ++Slice)
			{
				for (uint32 MipIndex = 0; MipIndex < MipCount; ++MipIndex)
				{
					const FTexture2DMipData& Mip = Faces[Slice].Mips[MipIndex];
					Records.push_back({
						.Record = {
							.Coordinate = Slice,
							.MipIndex = MipIndex,
							.Width = Mip.Width,
							.Height = Mip.Height,
							.RowPitch = Mip.RowPitch},
						.Data = FByteView(Mip.Pixels)});
				}
			}
		}
		TexturePayloadContainer::Serialize(Ar, Descriptor, Records);
		if (Ar.IsError() || Ar.IsSaving()) return;
		if (Descriptor.Dimension != ETexturePayloadDimension::TextureCube)
			return Reject(EArchiveFailureCode::InvalidData, "TextureCube payload dimension is invalid.");
		EPixelFormat PixelFormat = EPixelFormat::Unknown;
		if (!TexturePrivate::FromStablePixelFormat(static_cast<uint32>(Descriptor.StableFormat), PixelFormat))
			return Reject(EArchiveFailureCode::UnsupportedType,
				"Texture payload pixel format identifier is unsupported.");

		for (auto& Face : Faces) Face.Mips.clear();
		this->PixelFormat = PixelFormat;
		for (uint32 RecordIndex = 0; RecordIndex < Records.size(); ++RecordIndex)
		{
			const uint32 ExpectedSlice = RecordIndex / Descriptor.MipCount;
			const uint32 ExpectedMip = RecordIndex % Descriptor.MipCount;
			const TexturePayloadContainer::FRecord& Record = Records[RecordIndex].Record;
			if (Record.Coordinate != ExpectedSlice || Record.MipIndex != ExpectedMip
				|| Record.LayerPitch != 0 || Record.Width == 0 || Record.Height == 0
				|| Record.Width != Record.Height || Record.Width > MaximumTextureCubeDimension)
				return Reject(EArchiveFailureCode::InvalidData,
					"TextureCube payload subresource identity or dimensions are invalid.");

			FTexturePlatformData& Face = Faces[ExpectedSlice];
			Face.PixelFormat = PixelFormat;
			if (ExpectedMip > 0)
			{
				const FTexture2DMipData& PreviousMip = Face.Mips.back();
				if (Record.Width != std::max(PreviousMip.Width / 2, 1u)
					|| Record.Height != std::max(PreviousMip.Height / 2, 1u))
					return Reject(EArchiveFailureCode::InvalidData,
						"TextureCube payload mip dimensions are not a complete progression.");
			}
			else if (ExpectedSlice > 0)
			{
				const FTexture2DMipData& Reference = Faces[0].Mips[0];
				if (Record.Width != Reference.Width || Record.Height != Reference.Height)
					return Reject(EArchiveFailureCode::InvalidData,
						"TextureCube payload face dimensions do not match.");
			}
			const FPixelFormatLayout Layout = GetPixelFormatLayout(
				PixelFormat, Record.Width, Record.Height);
			if (Record.RowPitch != Layout.RowPitch || Record.ByteCount != Layout.DataSize)
				return Reject(EArchiveFailureCode::InvalidData,
					"Texture payload subresource layout does not match its format.");
			if (ExpectedSlice > 0)
			{
				const FTexture2DMipData& Reference = Faces[0].Mips[ExpectedMip];
				if (Record.Width != Reference.Width || Record.Height != Reference.Height
					|| Record.RowPitch != Reference.RowPitch
					|| Record.ByteCount != Reference.Pixels.size())
					return Reject(EArchiveFailureCode::InvalidData,
						"TextureCube payload faces have incompatible mip layouts.");
			}

			FTexture2DMipData& Mip = Face.Mips.emplace_back();
			Mip.Width = Record.Width;
			Mip.Height = Record.Height;
			Mip.RowPitch = Record.RowPitch;
			const FByteView Data = Records[RecordIndex].Data;
			Mip.Pixels = FSharedByteBuffer::Copy(Data);
		}
		if (!IsCompleteCubeMipChain(*this))
			return Reject(EArchiveFailureCode::InvalidData,
				"TextureCube payload mip chains are incomplete or invalid.");
	}

}
