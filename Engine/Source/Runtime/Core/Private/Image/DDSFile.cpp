#include "Image/DDSFile.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::Image
{
	namespace
	{
		constexpr uint32 LegacyBytes = 128, ExtendedBytes = 148;
		constexpr uint32 Pitch = 0x8, LinearSize = 0x80000, DepthFlag = 0x800000, MipFlag = 0x20000;
		constexpr uint32 Cube = 0x200, Faces = 0xfc00, Volume = 0x200000;
		constexpr uint32 Complex = 0x8, MipCaps = 0x400000;
		constexpr uint32 FourCC = 4;
		constexpr uint64 MaxSubresources = 65536;

		constexpr auto Tag(const char (&Text)[5]) -> uint32
		{
			return uint32(Text[0]) | uint32(Text[1]) << 8 | uint32(Text[2]) << 16 | uint32(Text[3]) << 24;
		}

		auto Invalid(std::string Message) -> std::unexpected<FImageError>
		{
			return std::unexpected(FImageError{EImageError::InvalidImage, std::move(Message)});
		}

		auto Unsupported(std::string Message) -> std::unexpected<FImageError>
		{
			return std::unexpected(FImageError{EImageError::UnsupportedFormat, std::move(Message)});
		}

		struct FEncoding
		{
			EDDSFormat Format;
			ERawImageFormat DecodedFormat;
			FImageBlock Block;
			uint32 Linear;
			uint32 SRGB = 0;
			uint32 Alias = 0;
			uint32 Alternate = 0;
		};

		constexpr FEncoding Encodings[] = {
			{EDDSFormat::R8, ERawImageFormat::G8, {1, 1}, 61},
			{EDDSFormat::R16, ERawImageFormat::G16, {1, 2}, 56},
			{EDDSFormat::R16F, ERawImageFormat::R16F, {1, 2}, 54},
			{EDDSFormat::RG8, ERawImageFormat::RG8, {1, 2}, 49},
			{EDDSFormat::RGBA8, ERawImageFormat::RGBA8, {1, 4}, 28, 29},
			{EDDSFormat::BGRA8, ERawImageFormat::RGBA8, {1, 4}, 87, 91},
			{EDDSFormat::BGRX8, ERawImageFormat::RGBA8, {1, 4}, 88, 93},
			{EDDSFormat::RGBA16F, ERawImageFormat::RGBA16F, {1, 8}, 10},
			{EDDSFormat::BC1, ERawImageFormat::RGBA8, {4, 8}, 71, 72, Tag("DXT1")},
			{EDDSFormat::BC2, ERawImageFormat::RGBA8, {4, 16}, 74, 75, Tag("DXT3")},
			{EDDSFormat::BC3, ERawImageFormat::RGBA8, {4, 16}, 77, 78, Tag("DXT5")},
			{EDDSFormat::BC4, ERawImageFormat::G8, {4, 8}, 80, 0, Tag("ATI1"), Tag("BC4U")},
			{EDDSFormat::BC4Signed, ERawImageFormat::R16F, {4, 8}, 81, 0, Tag("BC4S")},
			{EDDSFormat::BC5, ERawImageFormat::RG8, {4, 16}, 83, 0, Tag("ATI2"), Tag("BC5U")},
			{EDDSFormat::BC5Signed, ERawImageFormat::RGBA16F, {4, 16}, 84, 0, Tag("BC5S")},
			{EDDSFormat::BC6H, ERawImageFormat::RGBA16F, {4, 16}, 95},
			{EDDSFormat::BC6HSigned, ERawImageFormat::RGBA16F, {4, 16}, 96},
			{EDDSFormat::BC7, ERawImageFormat::RGBA8, {4, 16}, 98, 99}
		};

		// Return the equivalent typed code solely for storage lookup. Legacy gamma stays unknown.
		auto LegacyMasks(uint32 Flags, uint32 Bits, uint32 R, uint32 G, uint32 B, uint32 A)
			-> std::expected<uint32, FImageError>
		{
			if ((R & (G | B | A)) || (G & (B | A)) || (B & A)
				|| (Bits < 32 && ((R | G | B | A) >> Bits)) || bool(Flags & 1) != bool(A))
				return Invalid("DDS pixel masks contradict bit count or alpha flags");
			if (Flags == 0x20000 && !G && !B && !A)
			{
				if (Bits == 8 && R == 255) return 61;
				if (Bits == 16 && R == 65535) return 56;
			}
			if (Bits == 32 && G == 0xff00)
			{
				if (Flags == 0x41 && A == 0xff000000 && R == 255 && B == 0xff0000) return 28;
				if (R == 0xff0000 && B == 255)
				{
					if (Flags == 0x41 && A == 0xff000000) return 87;
					if (Flags == 0x40 && !A) return 88;
				}
			}
			return Unsupported("Unsupported DDS legacy channel masks");
		}
	}

	auto FDDSFile::ParseHeader(FByteView Header) -> std::expected<void, FImageError>
	{
		// Read fixed-width words only after checking the corresponding header length.
		if (Header.size() < LegacyBytes) return Invalid("Truncated DDS header");
		auto Word = [Header](uint32 Offset)
		{
			uint32 Value = 0;
			(void)ReadLittleEndianAt(Header, Offset, Value);
			return Value;
		};
		if (Word(0) != Tag("DDS ")) return Invalid("DDS magic");
		if (Word(4) != 124 || Word(76) != 32) return Invalid("DDS header or pixel format size");
		const uint32 Flags = Word(8), Caps = Word(108), Caps2 = Word(112);
		if ((Flags & 0x1007) != 0x1007 || !(Caps & 0x1000)) return Invalid("DDS required flags or texture caps");
		const uint32 PixelFlags = Word(80), Code = Word(84);
		const bool Extended = PixelFlags == FourCC && Code == Tag("DX10");
		if (Extended && Header.size() < ExtendedBytes) return Invalid("Truncated DDS DX10 header");
		const bool IsCube = Extended ? (Word(136) & 4) != 0 : (Caps2 & Cube) != 0;
		const bool IsVolume = (Caps2 & Volume) != 0;
		const uint32 Dimension = Extended ? Word(132) : (IsVolume ? 4u : 3u);
		Info.ArrayCount = Extended ? Word(140) : 1;
		Info.Extent = {Word(16), Word(12), IsVolume ? Word(24) : 1u};
		const auto& Base = Info.Extent;
		if (!Base.Width || !Base.Height || !Base.Depth || !Info.ArrayCount) return Invalid("DDS dimensions or array size");
		if (Dimension < 2 || Dimension > 4 || (Dimension == 2 && Base.Height != 1))
			return Invalid("DDS DX10 resource dimension");
		if (IsVolume != (Dimension == 4) || IsVolume != bool(Flags & DepthFlag)
			|| (IsVolume ? Info.ArrayCount != 1 : Word(24) > 1))
			return Invalid("DDS volume depth or array flags");
		const uint32 CubeBits = Caps2 & (Cube | Faces);
		if ((IsCube && (Dimension != 3 || Base.Width != Base.Height))
			|| (CubeBits && (!IsCube || CubeBits != (Cube | Faces))))
			return Invalid("DDS cube dimensions or face flags");
		Info.Dimension = IsCube ? EDDSDimension::Cube : IsVolume ? EDDSDimension::Volume
			: Dimension == 2 ? EDDSDimension::Texture1D : EDDSDimension::Texture2D;

		Info.MipCount = Flags & MipFlag ? Word(28) : 1;
		const uint32 FullCount = std::bit_width(std::max({Base.Width, Base.Height, Base.Depth}));
		if ((!(Flags & MipFlag) && Word(28) > 1) || !Info.MipCount || Info.MipCount > FullCount
			|| (Info.MipCount > 1 && !(Caps & MipCaps))
			|| ((Info.MipCount > 1 || IsCube || IsVolume) && !(Caps & Complex)))
			return Invalid("DDS mip count or complex caps");
		if (Info.MipCount != 1 && Info.MipCount != FullCount) return Unsupported("Partial DDS mip chain");

		if (Extended)
		{
			switch (Word(144))
			{
			case 0: break;
			case 1: Info.Alpha = EDDSAlpha::Straight; break;
			case 3: Info.Alpha = EDDSAlpha::Opaque; break;
			case 2: case 4: return Unsupported("DDS premultiplied or custom alpha");
			default: return Invalid("DDS DX10 alpha mode");
			}
		}
		uint32 Typed = Extended ? Word(128) : 0;
		if (PixelFlags & FourCC)
		{
			// NVTT marks XY normal maps without changing the two BC5 channels.
			constexpr uint32 NormalFlag = 0x80000000u;
			const bool NormalXY = PixelFlags == (FourCC | NormalFlag) && Code == Tag("ATI2") && Word(88) == Tag("A2XY");
			if ((!NormalXY && PixelFlags != FourCC) || !Code) return Invalid("DDS FourCC flags or value");
			if (Code == Tag("DXT2") || Code == Tag("DXT4")) return Unsupported("DDS premultiplied alpha");
		}
		else
		{
			auto Mask = LegacyMasks(PixelFlags, Word(88), Word(92), Word(96), Word(100), Word(104));
			if (!Mask) return std::unexpected(Mask.error());
			Typed = *Mask;
		}
		const auto* Encoding = std::ranges::find_if(Encodings, [&](const FEncoding& Entry)
		{
			if (Typed) return Typed == Entry.Linear || Typed == Entry.SRGB;
			return !Extended && (Code == Entry.Alias || Code == Entry.Alternate);
		});
		if (Encoding == std::end(Encodings))
			return Unsupported(std::format("Unsupported DDS {} {}", Extended ? "DXGI" : "FourCC", Extended ? Typed : Code));
		Info.Format = Encoding->Format;
		Info.DecodedFormat = Encoding->DecodedFormat;
		Info.Block = Encoding->Block;
		if (Extended) Info.Gamma = Typed == Encoding->SRGB ? EImageGammaSpace::SRGB : EImageGammaSpace::Linear;

		return BuildIndex(Extended ? ExtendedBytes : LegacyBytes, Flags, Word(20));
	}

	auto FDDSFile::BuildIndex(uint32 HeaderBytes, uint32 Flags, uint32 DeclaredPitch)
		-> std::expected<void, FImageError>
	{
		const uint64 Chains = uint64(Info.ArrayCount) * Info.FaceCount();
		if (Chains * Info.MipCount > MaxSubresources)
			return std::unexpected(FImageError{EImageError::ByteLimit,
				std::format("DDS subresource count exceeds {}", MaxSubresources)});
		const bool Compressed = Info.Block.Size > 1;
		if (Flags & (Compressed ? Pitch : LinearSize)) return Invalid("DDS pitch or linear size flag");
		bool Padded = false;
		FImageExtent Extent = Info.Extent;
		for (uint32 Index = 0; Index < Info.MipCount; ++Index)
		{
			auto& Mip = Mips[Index];
			Mip.Extent = Extent;
			Mip.Tight = GetTightImageLayout(Info.Block, Extent, Index ? Mips[Index - 1].Tight.EndOffset : 0);
			if (!Mip.Tight.TotalBytes) return Invalid(std::format("DDS mip {} size overflow", Index));
			const uint64 Row = Mip.Tight.RowPitch;
			const uint64 Aligned = (Row + 3) & ~uint64(3);
			if (!Index)
			{
				if ((Flags & LinearSize) && DeclaredPitch != Mip.Tight.TotalBytes) return Invalid("DDS linear size");
				if ((Flags & Pitch) && DeclaredPitch != Row)
				{
					if (HeaderBytes != LegacyBytes || DeclaredPitch != Aligned) return Invalid("DDS row pitch");
					Padded = true;
				}
			}
			Mip.FileOffset = HeaderBytes + ChainBytes;
			Mip.FileRowPitch = Padded ? Aligned : Row;
			const uint64 Rows = Mip.Tight.BlocksHigh * Extent.Depth;
			if (Rows > (UINT64_MAX - Mip.FileOffset) / Mip.FileRowPitch)
				return Invalid(std::format("DDS mip {} file offset overflow", Index));
			Mip.FileSlicePitch = Mip.FileRowPitch * Mip.Tight.BlocksHigh;
			ChainBytes += Mip.FileRowPitch * Rows;
			Extent = Extent.NextMip();
		}
		if (Chains > (UINT64_MAX - HeaderBytes) / ChainBytes) return Invalid("DDS array size overflow");
		Info.FileBytes = HeaderBytes + Chains * ChainBytes;
		return {};
	}

	auto FDDSFile::Inspect(FByteView Header) -> std::expected<FDDSInfo, FImageError>
	{
		FDDSFile File;
		if (auto Result = File.ParseHeader(Header); !Result) return std::unexpected(Result.error());
		return File.Info;
	}

	auto FDDSFile::Open(FSharedByteBuffer Bytes) -> std::expected<FDDSFile, FImageError>
	{
		FDDSFile File;
		if (auto Result = File.ParseHeader(Bytes.GetBytes()); !Result) return std::unexpected(Result.error());
		if (Bytes.GetSize() != File.Info.FileBytes)
			return Invalid(std::format("DDS payload length: expected {} bytes, got {}", File.Info.FileBytes, Bytes.GetSize()));
		File.Storage = std::move(Bytes);
		return File;
	}

	auto FDDSFile::GetMip(uint32 Layer, uint32 Face, uint32 Mip) const -> std::optional<FDDSMip>
	{
		if (Layer >= Info.ArrayCount || Face >= Info.FaceCount() || Mip >= Info.MipCount) return {};
		auto Result = Mips[Mip];
		// ParseHeader checked the entire repeated range before any coordinate can be queried.
		Result.FileOffset += (uint64(Layer) * Info.FaceCount() + Face) * ChainBytes;
		return Result;
	}

	auto FDDSFile::GetRow(uint32 Layer, uint32 Face, uint32 Mip, uint32 Z, uint32 Row) const -> FSharedByteBuffer
	{
		const auto Level = GetMip(Layer, Face, Mip);
		if (!Level || Z >= Level->Extent.Depth || Row >= Level->Tight.BlocksHigh) return {};
		return Storage.MakeView(Level->FileOffset + Z * Level->FileSlicePitch + Row * Level->FileRowPitch,
			Level->Tight.RowPitch);
	}
}
