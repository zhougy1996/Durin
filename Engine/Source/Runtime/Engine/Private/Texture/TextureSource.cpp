#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Texture/TextureSource.h"

#include "Hash/XxHash.h"

#include "SourceBulkCompression.h"

namespace Durin
{
	namespace
	{
		auto BytesPerTexel(ETextureSourceFormat Format) -> uint32
		{
			switch (Format)
			{
			case ETextureSourceFormat::R8_UNORM: return 1;
			case ETextureSourceFormat::RG8_UNORM:
			case ETextureSourceFormat::R16_FLOAT:
			case ETextureSourceFormat::G16_UNORM: return 2;
			case ETextureSourceFormat::RGBA8:
			case ETextureSourceFormat::R32_FLOAT: return 4;
			case ETextureSourceFormat::RGBA16_FLOAT:
			case ETextureSourceFormat::RGBA16_UNORM: return 8;
			case ETextureSourceFormat::RGBA32_FLOAT: return 16;
			default: return 0;
			}
		}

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
					if (BytesPerTexel(Layer.Format) == 0 || Layer.NumMips == 0)
						return false;
					for (uint32 MipIndex = 0; MipIndex < Layer.NumMips; ++MipIndex)
					{
						const uint32 Width = std::max(1u, Block.Width >> std::min(MipIndex, 31u));
						const uint32 Height = std::max(1u, Block.Height >> std::min(MipIndex, 31u));
						const uint32 Depth = Kind == ETextureSourceKind::Volume
							? std::max(1u, Block.Depth >> std::min(MipIndex, 31u)) : Block.Depth;
						Image::FImageInfo ImageInfo{.Width = Width, .Height = Height,
							.Depth = Depth, .SliceCount = Block.NumSlices,
							.Format = ToImageFormat(Layer.Format),
							.GammaSpace = ToImageGamma(GammaSpace)};
						uint64 Size = 0;
						if (!ImageInfo.GetByteSize(Size) || Offset > MaximumTextureSourceBytes
							|| Size > MaximumTextureSourceBytes - Offset)
							return false;
						if (BlockIndex == WantedBlock && LayerIndex == WantedLayer
							&& MipIndex == WantedMip)
							OutInfo = {.ImageInfo = ImageInfo, .PayloadOffset = Offset,
								.PayloadSize = Size};
						Offset += Size;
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
		if (SchemaVersion != TextureSourceSchemaVersion) return false;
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
		return InitLayeredImpl(InKind, InBlocks, InLayers, InGammaSpace,
			DecodedPayload, InSourceChannelCount, InTransparencyMask,
			PreferredCompression);
	}

	auto FTextureSource::InitLayeredImpl(ETextureSourceKind InKind,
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

	auto FTextureSource::Init2D(Image::FImageView Image, uint8 InSourceChannelCount,
		uint8 InTransparencyMask, ETextureSourceCompression PreferredCompression) -> bool
	{
		if (!Image.IsValid() || Image.GetInfo().Depth != 1
			|| Image.GetInfo().SliceCount != 1) return false;
		const FTextureSourceBlock Block{.Width = Image.GetInfo().Width,
			.Height = Image.GetInfo().Height};
		const FTextureSourceLayer Layer{.Format = ToTextureFormat(Image.GetInfo().Format)};
		return InitLayeredImpl(ETextureSourceKind::Texture2D,
			std::span(&Block, 1), std::span(&Layer, 1),
			ToTextureGamma(Image.GetInfo().GammaSpace), Image.GetPixels(),
			InSourceChannelCount, InTransparencyMask, PreferredCompression);
	}

	auto FTextureSource::InitCube(std::span<const Image::FImageView> Faces,
		uint8 InSourceChannelCount, uint8 InTransparencyMask,
		ETextureSourceCompression PreferredCompression) -> bool
	{
		if (Faces.size() != 6 || !Faces[0].IsValid()) return false;
		const Image::FImageInfo Info = Faces[0].GetInfo();
		if (Info.Width != Info.Height || Info.Depth != 1 || Info.SliceCount != 1)
			return false;
		FByteBuffer Bytes;
		uint64 FaceSize = 0;
		if (!Info.GetByteSize(FaceSize) || FaceSize > MaximumTextureSourceBytes / 6)
			return false;
		Bytes.reserve(static_cast<size_t>(FaceSize * 6));
		for (const Image::FImageView& Face : Faces)
		{
			if (!Face.IsValid() || Face.GetInfo() != Info) return false;
			const auto Pixels = Face.GetPixels();
			Bytes.insert(Bytes.end(), Pixels.begin(), Pixels.end());
		}
		const FTextureSourceBlock Block{.Width = Info.Width, .Height = Info.Height,
			.NumSlices = 6};
		const FTextureSourceLayer Layer{.Format = ToTextureFormat(Info.Format)};
		return InitLayeredImpl(ETextureSourceKind::TextureCube,
			std::span(&Block, 1), std::span(&Layer, 1), ToTextureGamma(Info.GammaSpace),
			Bytes, InSourceChannelCount, InTransparencyMask, PreferredCompression);
	}

	auto FTextureSource::InitVolume(Image::FImageView Image,
		ETextureSourceCompression PreferredCompression) -> bool
	{
		if (!Image.IsValid() || Image.GetInfo().Depth == 0
			|| Image.GetInfo().SliceCount != 1) return false;
		const FTextureSourceBlock Block{.Width = Image.GetInfo().Width,
			.Height = Image.GetInfo().Height, .Depth = Image.GetInfo().Depth};
		const FTextureSourceLayer Layer{.Format = ToTextureFormat(Image.GetInfo().Format)};
		return InitLayeredImpl(ETextureSourceKind::Volume,
			std::span(&Block, 1), std::span(&Layer, 1),
			ToTextureGamma(Image.GetInfo().GammaSpace), Image.GetPixels(), 0, 0,
			PreferredCompression);
	}

	auto FTextureSource::InitLongLatCube(Image::FImageView Image,
		uint8 InSourceChannelCount, uint8 InTransparencyMask,
		ETextureSourceCompression PreferredCompression) -> bool
	{
		if (!Image.IsValid() || Image.GetInfo().Depth != 1
			|| Image.GetInfo().SliceCount != 1) return false;
		const FTextureSourceBlock Block{.Width = Image.GetInfo().Width,
			.Height = Image.GetInfo().Height};
		const FTextureSourceLayer Layer{.Format = ToTextureFormat(Image.GetInfo().Format)};
		return InitLayeredImpl(ETextureSourceKind::LongLatCube,
			std::span(&Block, 1), std::span(&Layer, 1),
			ToTextureGamma(Image.GetInfo().GammaSpace), Image.GetPixels(),
			InSourceChannelCount, InTransparencyMask, PreferredCompression);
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
		if (!Stored) return false;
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
