#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "DerivedDataValue.h"
#include "PixelFormat.h"
#include "RHIDefinitions.h"
#include "Texture/Texture2DData.h"
#include "Texture/TextureDerivedData.h"

namespace Durin::TexturePrivate
{
	// A full mip chain halves each dimension down to one. The wire ID stride remains MaximumTextureMipCount.
	struct FTextureLayout
	{
		static constexpr uint32 MaxMips = std::bit_width(std::max({
			MaximumTexture2DDimension, MaximumTextureCubeDimension, MaximumVolumeTextureDimension}));
		static_assert(MaxMips <= MaximumTextureMipCount && MaxMips * TextureCubeFaceCount <= 256);

		struct FMip
		{
			uint32 Width = 0, Height = 0, Depth = 1, RowPitch = 0, DepthPitch = 0;
			auto operator==(const FMip&) const -> bool = default;
		};

		EPixelFormat Format = EPixelFormat::Unknown;
		uint32 MipCount = 0;
		std::array<FMip, MaxMips> Mips;

		// Values are sorted by ID, not by face or mip. Borrow the immutable table and retain
		// only the checked indices so assembly and selected reads need no second lookup.
		std::span<const DerivedData::FValueWithId> Values;
		std::array<std::array<uint8, MaxMips>, TextureCubeFaceCount> ValueIndices{};

		auto GetValue(uint32 Index, uint32 Face = 0) const -> const DerivedData::FValue&
		{ return Values[ValueIndices[Face][Index]].Value; }

		auto AddMip(uint32 Index, uint32 Face, const FMip& Mip, DerivedData::FValueId Id, uint64 Size) -> std::string
		{
			const auto It = std::ranges::lower_bound(Values, Id, {}, &DerivedData::FValueWithId::Id);
			if (It == Values.end() || It->Id != Id || It->Value.GetRawSize() != Size)
				return "Texture output mip block is missing or has the wrong size.";
			ValueIndices[Face][Index] = static_cast<uint8>(It - Values.begin());
			if (Face)
			{
				if (Mip != Mips[Index] || Size != GetValue(Index).GetRawSize())
					return "Texture output cube faces disagree.";
				return {};
			}

			if (Index == 0)
			{
				if (std::bit_width(std::max({Mip.Width, Mip.Height, Mip.Depth})) != MipCount)
					return "Texture output mip count does not match its dimensions.";
			}
			else
			{
				const auto& Previous = Mips[Index - 1];
				if (Mip.Width != std::max(1u, Previous.Width / 2) || Mip.Height != std::max(1u, Previous.Height / 2)
					|| Mip.Depth != std::max(1u, Previous.Depth / 2))
					return "Texture output mip progression is invalid.";
			}
			const auto Slice = GetPixelFormatLayout(Format, Mip.Width, Mip.Height);
			if (!Slice.DataSize || Slice.RowPitch != Mip.RowPitch || (Mip.DepthPitch && Slice.DataSize != Mip.DepthPitch)
				|| Slice.DataSize > MaximumTexturePayloadBytes / Mip.Depth || Size != Slice.DataSize * Mip.Depth)
				return "Texture output block does not match its format and pitches.";
			Mips[Index] = Mip;
			return {};
		}

		auto Make2DMip(uint32 Index, uint32 Face = 0) const -> FTexture2DMipData
		{
			const auto& Mip = Mips[Index];
			return {.Pixels = GetValue(Index, Face).GetData(), .Width = Mip.Width, .Height = Mip.Height, .RowPitch = Mip.RowPitch};
		}

		auto MakeFace(uint32 Face) const -> FTexturePlatformData
		{
			FTexturePlatformData Product;
			Product.PixelFormat = Format;
			Product.Mips.reserve(MipCount);
			for (uint32 Index = 0; Index < MipCount; ++Index) Product.Mips.push_back(Make2DMip(Index, Face));
			return Product;
		}
	};
}
#endif
