#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Texture/TextureSource.h"
#include "Texture/Texture2D.h"
#include "Logging/LogMacros.h"

#include "Hash/XxHash.h"
#include "Image/ImageLayout.h"
#include "Image/DDSFile.h"
#include "RHIDefinitions.h"
#include "Texture/TextureCubeData.h"
#include "Texture/TextureDerivedData.h"
#include "Texture/VolumeTextureBuild.h"

#include "SourceBulkCompression.h"

namespace Durin
{
	namespace
	{
		auto ToImageFormat(ETextureSourceFormat Format) -> Image::ERawImageFormat
		{
			switch (Format)
			{
			case ETextureSourceFormat::R8_UNORM: return Image::ERawImageFormat::G8;
			case ETextureSourceFormat::G16_UNORM: return Image::ERawImageFormat::G16;
			case ETextureSourceFormat::RG8_UNORM: return Image::ERawImageFormat::RG8;
			case ETextureSourceFormat::RGBA8: return Image::ERawImageFormat::RGBA8;
			case ETextureSourceFormat::RGBA16_UNORM: return Image::ERawImageFormat::RGBA16;
			case ETextureSourceFormat::R16_FLOAT: return Image::ERawImageFormat::R16F;
			case ETextureSourceFormat::RGBA16_FLOAT: return Image::ERawImageFormat::RGBA16F;
			case ETextureSourceFormat::R32_FLOAT: return Image::ERawImageFormat::R32F;
			case ETextureSourceFormat::RGBA32_FLOAT: return Image::ERawImageFormat::RGBA32F;
			default: return Image::ERawImageFormat::Invalid;
			}
		}

		auto ToImageGamma(ETextureSourceGammaSpace Gamma) -> Image::EImageGammaSpace
		{
			switch (Gamma)
			{
			case ETextureSourceGammaSpace::Linear: return Image::EImageGammaSpace::Linear;
			case ETextureSourceGammaSpace::SRGB: return Image::EImageGammaSpace::SRGB;
			default: return Image::EImageGammaSpace::Unknown;
			}
		}

		auto ToTextureFormat(Image::ERawImageFormat Format) -> ETextureSourceFormat
		{
			switch (Format)
			{
			case Image::ERawImageFormat::G8: return ETextureSourceFormat::R8_UNORM;
			case Image::ERawImageFormat::G16: return ETextureSourceFormat::G16_UNORM;
			case Image::ERawImageFormat::RG8: return ETextureSourceFormat::RG8_UNORM;
			case Image::ERawImageFormat::RGBA8: return ETextureSourceFormat::RGBA8;
			case Image::ERawImageFormat::RGBA16: return ETextureSourceFormat::RGBA16_UNORM;
			case Image::ERawImageFormat::R16F: return ETextureSourceFormat::R16_FLOAT;
			case Image::ERawImageFormat::RGBA16F: return ETextureSourceFormat::RGBA16_FLOAT;
			case Image::ERawImageFormat::R32F: return ETextureSourceFormat::R32_FLOAT;
			case Image::ERawImageFormat::RGBA32F: return ETextureSourceFormat::RGBA32_FLOAT;
			default: return ETextureSourceFormat::Invalid;
			}
		}

		auto ToTextureGamma(Image::EImageGammaSpace Gamma) -> ETextureSourceGammaSpace
		{
			switch (Gamma)
			{
			case Image::EImageGammaSpace::Linear: return ETextureSourceGammaSpace::Linear;
			case Image::EImageGammaSpace::SRGB: return ETextureSourceGammaSpace::SRGB;
			default: return ETextureSourceGammaSpace::Unknown;
			}
		}

		auto EncodeRunLength(FByteView Bytes) -> FByteBuffer
		{
			FByteBuffer Result;
			Result.reserve(Bytes.size());
			for (size_t Offset = 0; Offset < Bytes.size();)
			{
				uint8 Count = 1;
				while (Offset + Count < Bytes.size() && Count < 255
					&& Bytes[Offset + Count] == Bytes[Offset]) ++Count;
				Result.push_back(static_cast<std::byte>(Count));
				Result.push_back(Bytes[Offset]);
				Offset += Count;
			}
			return Result;
		}

		auto DecodeRunLength(FByteView Bytes, uint64 DecodedSize,
			FByteBuffer& OutBytes) -> bool
		{
			if ((Bytes.size() & 1u) != 0 || DecodedSize > MaximumTextureSourceBytes)
				return false;
			FByteBuffer Result;
			Result.reserve(static_cast<size_t>(DecodedSize));
			for (size_t Offset = 0; Offset < Bytes.size(); Offset += 2)
			{
				const uint8 Count = std::to_integer<uint8>(Bytes[Offset]);
				if (Count == 0 || Count > DecodedSize - Result.size()) return false;
				Result.insert(Result.end(), Count, Bytes[Offset + 1]);
			}
			if (Result.size() != DecodedSize) return false;
			OutBytes = std::move(Result);
			return true;
		}

		auto HasOnlyRGBA8Layers(std::span<const FTextureSourceLayer> Layers) -> bool
		{
			return std::ranges::all_of(Layers, [](const auto& Layer) { return Layer.Format == ETextureSourceFormat::RGBA8; });
		}

		auto TryOpaqueEncoding(FByteView Pixels, FByteBuffer& Stored, ETextureSourceCompression& Codec) -> void
		{
			bool Gray = true;
			for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
			{
				if (Pixels[Offset + 3] != std::byte{255}) return;
				if (Pixels[Offset] != Pixels[Offset + 1] || Pixels[Offset] != Pixels[Offset + 2]) Gray = false;
			}
			const size_t Channels = Gray ? 1 : 3;
			FByteBuffer Packed(Pixels.size() / 4 * Channels);
			for (size_t Pixel = 0; Pixel < Pixels.size() / 4; ++Pixel)
				std::copy_n(Pixels.data() + Pixel * 4, Channels, Packed.data() + Pixel * Channels);
			auto Candidate = SourceBulkCompression::Encode(Packed);
			if (Candidate.empty() || Candidate.size() >= Stored.size()) return;
			Stored = std::move(Candidate);
			Codec = Gray ? ETextureSourceCompression::OpaqueGrayZstd : ETextureSourceCompression::OpaqueRGBZstd;
		}

		auto IsKindValid(ETextureSourceKind Kind) -> bool
		{
			return Kind >= ETextureSourceKind::Texture2D
				&& Kind <= ETextureSourceKind::LongLatCube;
		}

		auto ResolveMipInfo(ETextureSourceKind Kind,
			ETextureSourceGammaSpace GammaSpace,
			std::span<const FTextureSourceBlock> Blocks,
			std::span<const FTextureSourceLayer> Layers,
			uint32 WantedBlock, uint32 WantedLayer, uint32 WantedMip,
			FTextureSourceMipInfo& OutInfo, uint64* OutTotal) -> bool
		{
			OutInfo = {};
			if (!IsKindValid(Kind) || GammaSpace > ETextureSourceGammaSpace::SRGB
				|| Blocks.empty() || Layers.empty())
				return false;
			uint64 Offset = 0;
			for (uint32 BlockIndex = 0; BlockIndex < Blocks.size(); ++BlockIndex)
			{
				const FTextureSourceBlock& Block = Blocks[BlockIndex];
				if (Block.Width == 0 || Block.Height == 0 || Block.Depth == 0
					|| Block.NumSlices == 0)
					return false;
				for (uint32 LayerIndex = 0; LayerIndex < Layers.size(); ++LayerIndex)
				{
					const FTextureSourceLayer& Layer = Layers[LayerIndex];
					const auto Format = ToImageFormat(Layer.Format);
					if (Format == Image::ERawImageFormat::Invalid || Layer.NumMips == 0)
						return false;
					const Image::FImageBlock Storage{1, Image::GetRawImageFormatInfo(Format).BytesPerPixel};
					Image::FImageExtent Extent{Block.Width, Block.Height, Block.Depth, Block.NumSlices};
					for (uint32 MipIndex = 0; MipIndex < Layer.NumMips; ++MipIndex)
					{
						const auto Layout = Image::GetTightImageLayout(Storage, Extent, Offset);
						if (!Layout.TotalBytes || Layout.TotalBytes > Image::MaximumRawImageBytes
							|| Layout.EndOffset > MaximumTextureSourceBytes)
							return false;
						if (BlockIndex == WantedBlock && LayerIndex == WantedLayer
							&& MipIndex == WantedMip)
							OutInfo = {.ImageInfo = {Extent.Width, Extent.Height, Extent.Depth, Extent.SliceCount,
								Format, ToImageGamma(GammaSpace)}, .PayloadOffset = Offset, .PayloadSize = Layout.TotalBytes};
						Offset = Layout.EndOffset;
						Extent = Extent.NextMip();
						if (Kind != ETextureSourceKind::Volume) Extent.Depth = Block.Depth;
					}
				}
			}
			if (OutTotal) *OutTotal = Offset;
			if (WantedBlock >= Blocks.size() || WantedLayer >= Layers.size()
				|| WantedMip >= Layers[WantedLayer].NumMips)
				return false;
			return true;
		}
	}

	auto FTextureSource::IsValid() const -> bool
	{
		if (SchemaVersion != TextureSourceSchemaVersion || RetainedDDS.size() > 1
			|| !FitsTextureSourceStorage(Payload.GetPayloadSize(), GetRetainedDDSSize())) return false;
		FTextureSourceMipInfo Ignored;
		uint64 Total = 0;
		if (!ResolveMipInfo(Kind, GammaSpace, Blocks, Layers, 0, 0, 0,
			Ignored, &Total)) return false;
		if (SourceChannelCount > 4) return false;
		if (DecodedPayloadSize != Total || (CanonicalPayloadHashLow == 0
			&& CanonicalPayloadHashHigh == 0)) return false;
		if (Compression == ETextureSourceCompression::Raw)
			return Payload.GetPayloadSize() == Total;
		if (Compression == ETextureSourceCompression::OpaqueGrayZstd || Compression == ETextureSourceCompression::OpaqueRGBZstd)
			return HasOnlyRGBA8Layers(Layers)
				&& Payload.GetPayloadSize() > 0 && Payload.GetPayloadSize() < Total;
		return (Compression == ETextureSourceCompression::RunLength
			|| Compression == ETextureSourceCompression::Zstd)
			&& Payload.GetPayloadSize() > 0 && Payload.GetPayloadSize() < Total;
	}

	auto FTextureSource::InitLayered(ETextureSourceKind InKind,
		std::span<const FTextureSourceBlock> InBlocks,
		std::span<const FTextureSourceLayer> InLayers,
		ETextureSourceGammaSpace InGammaSpace,
		FByteView DecodedPayload,
		uint8 InSourceChannelCount, uint8 InTransparencyMask,
		ETextureSourceCompression PreferredCompression) -> bool
	{
		if (PreferredCompression == ETextureSourceCompression::OpaqueGrayZstd
			|| PreferredCompression == ETextureSourceCompression::OpaqueRGBZstd)
			PreferredCompression = ETextureSourceCompression::Zstd;
		if (PreferredCompression != ETextureSourceCompression::Raw
			&& PreferredCompression != ETextureSourceCompression::RunLength
			&& PreferredCompression != ETextureSourceCompression::Zstd)
			return false;
		FTextureSourceMipInfo Ignored;
		uint64 Total = 0;
		if (InSourceChannelCount > 4 || !ResolveMipInfo(InKind, InGammaSpace,
			InBlocks, InLayers, 0, 0, 0, Ignored, &Total)
			|| Total != DecodedPayload.size()) return false;
		FTextureSource NewSource;
		NewSource.Kind = InKind;
		NewSource.GammaSpace = InGammaSpace;
		NewSource.Blocks.assign(InBlocks.begin(), InBlocks.end());
		NewSource.Layers.assign(InLayers.begin(), InLayers.end());
		NewSource.SourceChannelCount = InSourceChannelCount;
		NewSource.TransparencyMask = InTransparencyMask;
		NewSource.SchemaVersion = TextureSourceSchemaVersion;
		NewSource.DecodedPayloadSize = DecodedPayload.size();
		const FXxHash128 PayloadHash = FXxHash128::HashBuffer(DecodedPayload);
		NewSource.CanonicalPayloadHashLow = PayloadHash.HashLow;
		NewSource.CanonicalPayloadHashHigh = PayloadHash.HashHigh;
		FByteBuffer Stored;
		if (PreferredCompression == ETextureSourceCompression::RunLength)
			Stored = EncodeRunLength(DecodedPayload);
		if (PreferredCompression == ETextureSourceCompression::Zstd)
		{
			Stored = SourceBulkCompression::Encode(DecodedPayload);
			if (Stored.empty()) return false;
			if (HasOnlyRGBA8Layers(InLayers))
				TryOpaqueEncoding(DecodedPayload, Stored, PreferredCompression);
		}
		if (!Stored.empty() && Stored.size() < DecodedPayload.size())
		{
			NewSource.Compression = PreferredCompression;
			if (!NewSource.Payload.UpdatePayload(Stored)) return false;
		}
		else
		{
			NewSource.Compression = ETextureSourceCompression::Raw;
			if (!NewSource.Payload.UpdatePayload(DecodedPayload)) return false;
		}
		if (!NewSource.IsValid()) return false;
		DTexture* PreviousOwner = Owner;
		InvalidateMipData();
		*this = std::move(NewSource);
		Owner = PreviousOwner;
		return true;
	}

	namespace
	{
		auto InitSingleImage(FTextureSource& Source, ETextureSourceKind Kind, const Image::FImageView& Image,
			uint8 SourceChannelCount, uint8 TransparencyMask, ETextureSourceCompression Compression) -> bool
		{
			const auto& Info = Image.GetInfo();
			if (!Image.IsValid() || Info.SliceCount != 1 || (Kind != ETextureSourceKind::Volume && Info.Depth != 1))
				return false;

			const FTextureSourceBlock Block{.Width = Info.Width, .Height = Info.Height, .Depth = Info.Depth};
			const FTextureSourceLayer Layer{.Format = ToTextureFormat(Info.Format)};
			return Source.InitLayered(Kind, std::span(&Block, 1), std::span(&Layer, 1),
				ToTextureGamma(Info.GammaSpace), Image.GetPixels(), SourceChannelCount, TransparencyMask, Compression);
		}

		auto AreValidCubeFaces(const auto& Faces) -> bool
		{
			if (Faces.size() != TextureCubeFaceCount) return false;
			const auto& Info = Faces.front().GetInfo();
			if (Info.Width != Info.Height || Info.Depth != 1 || Info.SliceCount != 1)
				return false;
			for (const auto& Face : Faces)
				if (!Face.IsValid() || Face.GetInfo() != Info) return false;
			return Faces.front().GetPixels().size() <= MaximumTextureSourceBytes / TextureCubeFaceCount;
		}

		auto InitCubeFromValidatedFaces(FTextureSource& Source, const auto& Faces,
			uint8 SourceChannelCount, uint8 TransparencyMask, ETextureSourceCompression Compression,
			std::span<const FTextureCubeFaceImages::FLevel> Lower = {}) -> bool
		{
			FByteBuffer Bytes;
			uint64 Size = Faces.front().GetPixels().size() * TextureCubeFaceCount;
			for (const auto& Level : Lower) Size += Level.front().GetPixels().size() * TextureCubeFaceCount;
			if (Size > MaximumTextureSourceBytes) return false;
			Bytes.reserve(static_cast<size_t>(Size));
			auto Append = [&](const auto& Level) {
				for (const auto& Face : Level)
				{
					const auto Pixels = Face.GetPixels();
					Bytes.insert(Bytes.end(), Pixels.begin(), Pixels.end());
				}
			};
			Append(Faces);
			for (const auto& Level : Lower) Append(Level);
			const auto& Info = Faces.front().GetInfo();
			const FTextureSourceBlock Block{.Width = Info.Width, .Height = Info.Height,
				.NumSlices = TextureCubeFaceCount};
			const FTextureSourceLayer Layer{.Format = ToTextureFormat(Info.Format), .NumMips = uint32(1 + Lower.size())};
			return Source.InitLayered(ETextureSourceKind::TextureCube,
				std::span(&Block, 1), std::span(&Layer, 1), ToTextureGamma(Info.GammaSpace),
				Bytes, SourceChannelCount, TransparencyMask, Compression);
		}
	}

	static auto PrepareMipChain(ETextureSourceKind Kind, std::span<const Image::FImageView> Mips,
		uint8 SourceChannelCount, uint8 TransparencyMask) -> std::optional<FTextureSource>
	{
		if (Mips.empty())
		{
			DURIN_WARN("Texture source mip chain is empty.");
			return std::nullopt;
		}
		const Image::FImageInfo Base = Mips[0].GetInfo();
		if (Kind == ETextureSourceKind::Texture2D && Base.Depth != 1) return std::nullopt;
		if (Mips.size() != 1 && Mips.size() != std::bit_width(std::max({Base.Width, Base.Height, Base.Depth}))) return std::nullopt;
		const auto& Buffer = Mips.front().GetBuffer();
		bool bPacked = true;
		uint64 Total = 0;
		for (size_t Index = 0; Index < Mips.size(); ++Index)
		{
			const auto& Info = Mips[Index].GetInfo();
			if (!Mips[Index].IsValid() || Info.Format != Base.Format
				|| Mips[Index].GetPixels().size() > MaximumTextureSourceBytes - Total
				|| Info.GammaSpace != Base.GammaSpace || Info.Depth != std::max(1u, Base.Depth >> Index)
				|| Info.SliceCount != 1
				|| Info.Width != std::max(1u, Base.Width >> std::min<size_t>(Index, 31))
				|| Info.Height != std::max(1u, Base.Height >> std::min<size_t>(Index, 31)))
			{
				DURIN_WARN("Texture source mip {} is non-canonical ({}x{}, depth {}, slices {}).",
					Index, Info.Width, Info.Height, Info.Depth, Info.SliceCount);
				return std::nullopt;
			}
			bPacked = bPacked && Total <= Buffer.GetSize() && Mips[Index].GetBuffer().SharesStorageWith(Buffer)
				&& Mips[Index].GetPixels().data() == Buffer.data() + Total;
			Total += Mips[Index].GetPixels().size();
		}
		// DDS views already cover one contiguous allocation. Other callers can supply separate images.
		FByteView Bytes = Buffer.GetBytes();
		FByteBuffer Packed;
		if (!bPacked || Total != Buffer.GetSize())
		{
			Packed.reserve(static_cast<size_t>(Total));
			for (const auto& Mip : Mips)
			{
				const auto Pixels = Mip.GetPixels();
				Packed.insert(Packed.end(), Pixels.begin(), Pixels.end());
			}
			Bytes = Packed;
		}
		FTextureSource NewSource;
		const FTextureSourceBlock Block{.Width = Base.Width, .Height = Base.Height, .Depth = Base.Depth};
		const FTextureSourceLayer Layer{.Format = ToTextureFormat(Base.Format),
			.NumMips = static_cast<uint32>(Mips.size())};
		if (Layer.Format == ETextureSourceFormat::Invalid
			|| !NewSource.InitLayered(Kind,
				std::span(&Block, 1), std::span(&Layer, 1),
				Base.GammaSpace == Image::EImageGammaSpace::SRGB
					? ETextureSourceGammaSpace::SRGB : ETextureSourceGammaSpace::Linear,
				Bytes, SourceChannelCount, TransparencyMask,
				ETextureSourceCompression::Zstd))
		{
			DURIN_WARN("Texture supplied mip chain could not be initialized.");
			return std::nullopt;
		}
		return NewSource;
	}

	auto PrepareTexture2DSourceMipChain(std::span<const Image::FImageView> Mips,
		uint8 SourceChannelCount, uint8 TransparencyMask) -> std::optional<FTextureSource>
	{
		return PrepareMipChain(ETextureSourceKind::Texture2D, Mips, SourceChannelCount, TransparencyMask);
	}

	auto PrepareVolumeSourceMipChain(std::span<const Image::FImageView> Mips) -> std::optional<FTextureSource>
	{
		return PrepareMipChain(ETextureSourceKind::Volume, Mips, 0, 0);
	}

	auto FTextureSource::Init2D(Image::FImageView Image, uint8 InSourceChannelCount,
		uint8 InTransparencyMask, ETextureSourceCompression PreferredCompression) -> bool
	{
		return InitSingleImage(*this, ETextureSourceKind::Texture2D, Image,
			InSourceChannelCount, InTransparencyMask, PreferredCompression);
	}

	auto FTextureSource::InitLongLatCube(Image::FImageView Image,
		uint8 InSourceChannelCount, uint8 InTransparencyMask,
		ETextureSourceCompression PreferredCompression) -> bool
	{
		return InitSingleImage(*this, ETextureSourceKind::LongLatCube, Image,
			InSourceChannelCount, InTransparencyMask, PreferredCompression);
	}

	auto FTextureSource::InitVolume(Image::FImageView Image,
		ETextureSourceCompression PreferredCompression) -> bool
	{
		return InitSingleImage(*this, ETextureSourceKind::Volume, Image, 0, 0, PreferredCompression);
	}

	auto FTextureCubeFaceImages::AppendLevel(uint32 Dimension, const FSharedByteBuffer& Pixels) -> bool
	{
		if (!Dimension || Dimension > MaximumTextureCubeDimension) return false;
		const uint64 FaceBytes = uint64(Dimension) * Dimension * 4;
		if (Pixels.GetSize() != FaceBytes * TextureCubeFaceCount) return false;
		FLevel Level;
		for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
		{
			auto Image = Image::FImage::TryCreate({.Width = Dimension, .Height = Dimension,
				.Format = Image::ERawImageFormat::RGBA8}, Pixels.MakeView(Face * FaceBytes, FaceBytes));
			if (!Image) return false;
			Level[Face] = std::move(*Image);
		}
		if (Faces.front().IsValid()) LowerMips.push_back(std::move(Level));
		else Faces = std::move(Level);
		return true;
	}

	auto FTextureCubeFaceImages::IsValid() const -> bool
	{
		auto Info = Faces.front().GetInfo();
		if (!SourceChannelCount || SourceChannelCount > 4 || (TransparencyMask >> TextureCubeFaceCount)
			|| Info.Format != Image::ERawImageFormat::RGBA8 || Info.GammaSpace != Image::EImageGammaSpace::Unknown
			|| !AreValidCubeFaces(Faces) || Info.Width > MaximumTextureCubeDimension
			|| (!LowerMips.empty() && LowerMips.size() + 1 != std::bit_width(Info.Width))) return false;
		for (const auto& Level : LowerMips)
		{
			Info.Width /= 2;
			Info.Height = Info.Width;
			if (Level.front().GetInfo() != Info || !AreValidCubeFaces(Level)) return false;
		}
		return true;
	}

	auto FTextureSource::InitCube(const FTextureCubeFaceImages& Images) -> bool
	{
		return Images.IsValid() && InitCubeFromValidatedFaces(*this, Images.Faces,
			Images.SourceChannelCount, Images.TransparencyMask, ETextureSourceCompression::Zstd, Images.LowerMips);
	}

	auto FTextureSource::InitCube(std::span<const Image::FImageView> Faces,
		uint8 InSourceChannelCount, uint8 InTransparencyMask,
		ETextureSourceCompression PreferredCompression) -> bool
	{
		return InSourceChannelCount <= 4 && AreValidCubeFaces(Faces)
			&& InitCubeFromValidatedFaces(*this, Faces, InSourceChannelCount, InTransparencyMask, PreferredCompression);
	}

	static auto BindDDS(FXxHash128 Source, FXxHash128 Encoding) -> FXxHash128
	{
		FXxHash128Builder Builder;
		Builder.UpdateValue(uint32(1));
		Builder.UpdateValue(Source);
		Builder.UpdateValue(Encoding);
		return Builder.Finalize();
	}

	auto FTextureSource::FromDDS2D(FSharedByteBuffer Bytes, bool PreserveBlocks)
		-> std::expected<FTextureSource, std::string>
	{
		if (Bytes.GetSize() > MaximumTextureSourceBytes) return std::unexpected("DDS exceeds the source budget.");
		auto File = Image::FDDSFile::Open(Bytes);
		if (!File) return std::unexpected(File.error().ToString());
		const auto& Header = File->GetInfo();
		if (Header.Dimension != Image::EDDSDimension::Texture2D || Header.ArrayCount != 1
			|| std::max(Header.Extent.Width, Header.Extent.Height) > MaximumTexture2DDimension)
			return std::unexpected("DDS requires a single 2D texture within the dimension limit.");
		auto Decoded = File->Decode({.MaximumDecodedBytes = MaximumTextureSourceBytes});
		if (!Decoded) return std::unexpected(Decoded.error().ToString());
		const auto& Info = Decoded->Source;
		if (Info.Gamma == Image::EImageGammaSpace::Unknown && Info.DecodedFormat == Image::ERawImageFormat::RGBA8)
		{
			// Only legacy DDS color defaults to sRGB. Retag views without converting texels.
			uint64 Offset = 0;
			for (auto& Mip : Decoded->Mips)
			{
				auto Descriptor = Mip.GetInfo();
				Descriptor.GammaSpace = Image::EImageGammaSpace::SRGB;
				Mip = Image::FImageView(Descriptor, Mip.GetBuffer(), Offset);
				Offset += Mip.GetPixels().size();
			}
		}
		uint8 Channels = Image::GetRawImageFormatInfo(Info.DecodedFormat).ChannelCount;
		if (Info.Format == Image::EDDSFormat::BC5Signed) Channels = 2;
		if (Info.Format == Image::EDDSFormat::BC6H || Info.Format == Image::EDDSFormat::BC6HSigned
			|| Info.Format == Image::EDDSFormat::BGRX8) Channels = 3;
		auto Source = PrepareTexture2DSourceMipChain(Decoded->Mips, Channels, Decoded->bHasTransparency ? 1 : 0);
		if (!Source) return std::unexpected("DDS mip chain cannot form a Texture2D source.");
		using enum Image::EDDSFormat;
		if (PreserveBlocks && (Info.Format == BC1 || Info.Format == BC3 || Info.Format == BC5 || Info.Format == BC7))
		{
			const auto Stored = Source->Payload.GetPayloadSize();
			if (!FitsTextureSourceStorage(Stored, Bytes.GetSize()))
				return std::unexpected(std::format("Retaining DDS requires {} stored bytes. Limit is {}. Import decoded-only instead.",
					Stored + Bytes.GetSize(), MaximumTextureSourceBytes));
			auto& Attachment = Source->RetainedDDS.emplace_back();
			if (!Attachment.File.UpdatePayload(std::move(Bytes)))
				return std::unexpected("Could not retain DDS blocks.");
			const auto Binding = BindDDS(Source->GetIdentity(), Attachment.File.GetPayloadId());
			Attachment.BindingLow = Binding.HashLow;
			Attachment.BindingHigh = Binding.HashHigh;
		}
		return std::move(*Source);
	}

	auto FTextureSource::ReadRetainedDDS() const -> std::expected<FSharedByteBuffer, std::string>
	{
		if (RetainedDDS.empty()) return FSharedByteBuffer{};
		if (!IsValid() || Kind != ETextureSourceKind::Texture2D || !GetRetainedDDSSize())
			return std::unexpected("Invalid retained DDS storage.");
		const auto& Attachment = RetainedDDS.front();
		const auto Binding = BindDDS(GetIdentity(), Attachment.File.GetPayloadId());
		if (Attachment.Version != 1 || Binding.HashLow != Attachment.BindingLow || Binding.HashHigh != Attachment.BindingHigh)
			return std::unexpected("Invalid retained DDS version or source binding.");
		auto Bytes = Attachment.File.GetPayload().GetResult();
		if (!Bytes || FXxHash128::HashBuffer(Bytes->GetBytes()) != Attachment.File.GetPayloadId())
			return std::unexpected("Retained DDS integrity check failed.");
		return *Bytes;
	}

	auto FTextureSource::Recompress(ETextureSourceCompression PreferredCompression) -> bool
	{
		// Decode a detached snapshot so failed operations cannot change this residency.
		FTextureSource Snapshot = *this;
		Snapshot.MipDataState = std::make_shared<FMipDataState>();
		const FMipData Original = Snapshot.GetMipData();
		if (!Original.IsValid()) return false;
		FTextureSource Candidate;
		if (!Candidate.InitLayered(Kind, Blocks, Layers, GammaSpace,
			Original.GetData().GetBytes(), SourceChannelCount, TransparencyMask,
			PreferredCompression)) return false;
		const FMipData Verified = Candidate.GetMipData();
		if (!Verified.IsValid() || Candidate.GetIdentity() != GetIdentity()
			|| !std::ranges::equal(Original.GetData().GetBytes(), Verified.GetData().GetBytes()))
			return false;
		const auto Stored = Candidate.Payload.GetPayload().GetResult();
		if (!Stored || !FitsTextureSourceStorage(Stored->GetSize(), GetRetainedDDSSize())) return false;
		if (Compression == Candidate.Compression
			&& Payload.GetPayloadId() == Candidate.Payload.GetPayloadId()) return true;
		FEditorBulkData Replacement(Payload.GetInstanceId());
		if (!Replacement.UpdatePayload(*Stored)) return false;
		// Detach rather than clearing residency shared with independent source copies.
		auto NewState = std::make_shared<FMipDataState>();
		Payload = std::move(Replacement);
		Compression = Candidate.Compression;
		MipDataState = std::move(NewState);
		return true;
	}

	auto FTextureSource::Reset() -> void
	{
		DTexture* PreviousOwner = Owner;
		InvalidateMipData();
		*this = {};
		Owner = PreviousOwner;
	}

	auto FTextureSource::GetIdentity() const -> FXxHash128
	{
		if (!IsValid()) return {};
		FXxHash128Builder Builder;
		Builder.UpdateValue(SchemaVersion);
		Builder.UpdateValue(Kind);
		Builder.UpdateValue(GammaSpace);
		Builder.UpdateValue(SourceChannelCount);
		Builder.UpdateValue(TransparencyMask);
		for (const FTextureSourceBlock& Block : Blocks)
		{
			Builder.UpdateValue(Block.Width); Builder.UpdateValue(Block.Height);
			Builder.UpdateValue(Block.Depth); Builder.UpdateValue(Block.NumSlices);
		}
		for (const FTextureSourceLayer& Layer : Layers)
		{
			Builder.UpdateValue(Layer.Format); Builder.UpdateValue(Layer.NumMips);
		}
		const uint64 CanonicalSize = DecodedPayloadSize;
		const FXxHash128 CanonicalHash{.HashLow = CanonicalPayloadHashLow,
			.HashHigh = CanonicalPayloadHashHigh};
		Builder.UpdateValue(CanonicalSize);
		Builder.UpdateValue(CanonicalHash);
		return Builder.Finalize();
	}

	auto FTextureSource::GetMipInfo(uint32 BlockIndex, uint32 LayerIndex,
		uint32 MipIndex) const -> FTextureSourceMipInfo
	{
		FTextureSourceMipInfo Result;
		if (SchemaVersion != TextureSourceSchemaVersion
			|| !ResolveMipInfo(Kind, GammaSpace, Blocks, Layers, BlockIndex,
				LayerIndex, MipIndex, Result, nullptr)) return {};
		return Result;
	}

	auto FTextureSource::CopyTornOff() const -> FTextureSource
	{
		FTextureSource Copy = *this;
		Copy.Owner = nullptr;
		Copy.MipDataState = std::make_shared<FMipDataState>();
		return Copy;
	}

	auto FTextureSource::GetMipData() const -> FMipData
	{
		if (!IsValid()) return {};
		const std::shared_ptr<FMipDataState> State = MipDataState;
		std::lock_guard Lock(State->Mutex);
		if (State->LockedMipData.IsEmpty())
		{
			const FPackageResourceReadResult Read = Payload.GetPayload().GetResult();
			if (!Read) return {};
			FSharedByteBuffer Decoded = *Read;
			if (Compression == ETextureSourceCompression::RunLength)
			{
				FByteBuffer Bytes;
				if (!DecodeRunLength(Read->GetBytes(), DecodedPayloadSize, Bytes))
					return {};
				Decoded = FSharedByteBuffer::Take(std::move(Bytes));
			}
			if (Compression != ETextureSourceCompression::Raw && Compression != ETextureSourceCompression::RunLength)
			{
				FByteBuffer Bytes;
				const size_t Channels = Compression == ETextureSourceCompression::OpaqueGrayZstd ? 1
					: Compression == ETextureSourceCompression::OpaqueRGBZstd ? 3 : 4;
				const uint64 PackedSize = Channels == 4 ? DecodedPayloadSize : DecodedPayloadSize / 4 * Channels;
				if (!SourceBulkCompression::Decode(Read->GetBytes(), PackedSize, MaximumTextureSourceBytes, Bytes)) return {};
				if (Channels != 4)
				{
					Bytes.resize(static_cast<size_t>(DecodedPayloadSize));
					// Expand backwards so unread packed pixels survive the in-place conversion.
					for (size_t I = Bytes.size() / 4; I-- > 0;)
					{
						const auto* Pixel = Bytes.data() + I * Channels;
						const auto R = Pixel[0], G = Pixel[Channels == 1 ? 0 : 1], B = Pixel[Channels - 1];
						Bytes[4 * I] = R; Bytes[4 * I + 1] = G; Bytes[4 * I + 2] = B; Bytes[4 * I + 3] = std::byte{255};
					}
				}
				Decoded = FSharedByteBuffer::Take(std::move(Bytes));
			}
			if (FXxHash128::HashBuffer(Decoded.GetBytes()) != FXxHash128{
					.HashLow = CanonicalPayloadHashLow,
					.HashHigh = CanonicalPayloadHashHigh}) return {};
			State->LockedMipData = std::move(Decoded);
		}
		return FMipData(*this, State->LockedMipData);
	}

	auto FTextureSource::FMipData::GetMipData(uint32 BlockIndex,
		uint32 LayerIndex, uint32 MipIndex) const -> FSharedByteBuffer
	{
		if (!IsValid()) return {};
		const FTextureSourceMipInfo Info =
			Source->GetMipInfo(BlockIndex, LayerIndex, MipIndex);
		return Info.IsValid()
			? MipData.MakeView(Info.PayloadOffset, Info.PayloadSize)
			: FSharedByteBuffer{};
	}

	auto FTextureSource::FMipData::GetMipImage(uint32 BlockIndex,
		uint32 LayerIndex, uint32 MipIndex) const -> Image::FImageView
	{
		if (!IsValid()) return {};
		const FTextureSourceMipInfo Info =
			Source->GetMipInfo(BlockIndex, LayerIndex, MipIndex);
		return Info.IsValid()
			? Image::FImageView(Info.ImageInfo, MipData, Info.PayloadOffset)
			: Image::FImageView{};
	}

	auto FTextureSource::ReleaseSourceMemory() const -> void
	{
		InvalidateMipData();
	}
} // namespace Durin

#endif
