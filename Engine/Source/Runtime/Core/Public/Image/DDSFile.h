#pragma once

#include "Image/Image.h"
#include "Image/ImageLayout.h"
#include "Serialization/SharedByteBuffer.h"

namespace Durin::Image
{
	enum class EDDSDimension : uint8 { Texture1D, Texture2D, Cube, Volume };
	enum class EDDSAlpha : uint8 { Unknown, Straight, Opaque };
	enum class EDDSFormat : uint8
	{
		R8, R16, RG8, RGBA8, BGRA8, BGRX8, RGBA16F,
		BC1, BC2, BC3, BC4, BC4Signed, BC5, BC5Signed, BC6H, BC6HSigned, BC7, R16F
	};

	struct FDDSInfo
	{
		EDDSDimension Dimension = EDDSDimension::Texture2D;
		EDDSFormat Format = EDDSFormat::RGBA8;
		ERawImageFormat DecodedFormat = ERawImageFormat::Invalid;
		FImageBlock Block;
		EImageGammaSpace Gamma = EImageGammaSpace::Unknown;
		EDDSAlpha Alpha = EDDSAlpha::Unknown;
		FImageExtent Extent;
		uint32 ArrayCount = 1;
		uint32 MipCount = 1;
		uint64 FileBytes = 0;

		auto FaceCount() const -> uint32 { return Dimension == EDDSDimension::Cube ? 6u : 1u; }
	};

	struct FDecodedDDS
	{
		FDDSInfo Source;
		// One shared allocation, ordered by mip, array element, cube face, then depth plane.
		std::vector<FImageView> Mips;
		bool bHasTransparency = false;
	};

	struct FDDSDecodeOptions
	{
		uint64 MaximumDecodedBytes = MaximumRawImageBytes;
	};

	struct FDDSMip
	{
		FImageExtent Extent;
		// Tight.EndOffset is relative to the start of one unpacked face chain.
		FTightImageLayout Tight;
		uint64 FileOffset = 0;
		uint64 FileRowPitch = 0;
		uint64 FileSlicePitch = 0;
	};

	// Inspection validates the complete header and computes the required file length.
	// Only Open verifies payload availability and returns an owner of the captured bytes.
	class FDDSFile
	{
	public:
		CORE_API static auto Inspect(FByteView Header) -> std::expected<FDDSInfo, FImageError>;
		CORE_API static auto Open(FSharedByteBuffer Bytes) -> std::expected<FDDSFile, FImageError>;
		auto GetInfo() const -> const FDDSInfo& { return Info; }
		CORE_API auto GetMip(uint32 Layer, uint32 Face, uint32 Mip) const -> std::optional<FDDSMip>;
		// Coordinates index storage rows (block rows for BC). The retained view excludes padding.
		CORE_API auto GetRow(uint32 Layer, uint32 Face, uint32 Mip, uint32 Z, uint32 Row) const -> FSharedByteBuffer;
		CORE_API auto Decode(const FDDSDecodeOptions& Options = {}) const -> std::expected<FDecodedDDS, FImageError>;

	private:
		FDDSFile() = default;
		auto ParseHeader(FByteView Header) -> std::expected<void, FImageError>;
		auto BuildIndex(uint32 HeaderBytes, uint32 Flags, uint32 DeclaredPitch)
			-> std::expected<void, FImageError>;

		FDDSInfo Info;
		FSharedByteBuffer Storage;
		// All faces and layers use the same mip chain.
		std::array<FDDSMip, 32> Mips{};
		uint64 ChainBytes = 0;
	};
}
