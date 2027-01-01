#pragma once

#include "CoreMinimal.h"

#include "RHIResources.h"

namespace Durin::RDGPrivate
{
	struct FTextureDescriptorKey final
	{
		ETextureDimension Dimension = ETextureDimension::Texture2D;
		ETextureCreateFlags Flags = ETextureCreateFlags::None;
		EPixelFormat Format = EPixelFormat::Unknown;
		FIntPoint Extent{1, 1};
		uint16 Depth = 1;
		uint16 ArraySize = 1;
		uint8 NumMips = 1;
		uint8 NumSamples = 1;
		EClearBinding ClearBinding = EClearBinding::None;
		std::array<uint32, 4> ClearValue{};
		bool bAliasable = false;

		auto operator==(const FTextureDescriptorKey&) const -> bool = default;
	};

	struct FBufferDescriptorKey final
	{
		uint32 Size = 0;
		uint32 Stride = 0;
		EBufferUsageFlags Usage = EBufferUsageFlags::None;
		bool bAliasable = false;

		auto operator==(const FBufferDescriptorKey&) const -> bool = default;
	};

	// Hash semantic fields only: descriptor struct padding is not identity.
	struct FDescriptorHash final
	{
		static auto Combine(size_t& Hash, uint64 Value) -> void
		{
			Hash ^= std::hash<uint64>{}(Value) + size_t(0x9e3779b9)
				+ (Hash << 6) + (Hash >> 2);
		}

		auto operator()(const FTextureDescriptorKey& Key) const -> size_t
		{
			size_t Hash = 0;
			for (uint64 Value : {uint64(Key.Dimension), uint64(Key.Flags),
				uint64(Key.Format), uint64(Key.Extent.x), uint64(Key.Extent.y),
				uint64(Key.Depth), uint64(Key.ArraySize), uint64(Key.NumMips),
				uint64(Key.NumSamples), uint64(Key.ClearBinding)})
				Combine(Hash, Value);
			for (uint32 Value : Key.ClearValue)
				Combine(Hash, Value);
			Combine(Hash, Key.bAliasable);
			return Hash;
		}

		auto operator()(const FBufferDescriptorKey& Key) const -> size_t
		{
			size_t Hash = 0;
			Combine(Hash, Key.Size);
			Combine(Hash, Key.Stride);
			Combine(Hash, uint64(Key.Usage));
			Combine(Hash, Key.bAliasable);
			return Hash;
		}
	};

	// Different native objects may share storage without sharing their clear values.
	inline auto MakeStorageKey(const FRHITextureDesc& Desc, bool bAliasable) -> FTextureDescriptorKey
	{
		return {
			.Dimension = Desc.Dimension,
			.Flags = Desc.Flags,
			.Format = Desc.Format,
			.Extent = Desc.Extent,
			.Depth = Desc.Depth,
			.ArraySize = Desc.ArraySize,
			.NumMips = Desc.NumMips,
			.NumSamples = Desc.NumSamples,
			.bAliasable = bAliasable};
	}

	inline auto MakeDescriptorKey(const FRHITextureDesc& Desc, bool bAliasable) -> FTextureDescriptorKey
	{
		auto Key = MakeStorageKey(Desc, bAliasable);
		Key.ClearBinding = Desc.ClearValue.Binding;
		// Hash and compare only the active fields. Both signs of zero denote the same clear.
		const auto FloatKey = [](float Value) { return Value == 0.0f ? 0u : std::bit_cast<uint32>(Value); };
		const auto& Clear = Desc.ClearValue.ClearValue;
		switch (Key.ClearBinding)
		{
		case EClearBinding::Color:
			std::ranges::transform(Clear.Color, Key.ClearValue.begin(), FloatKey);
			break;
		case EClearBinding::DepthStencil:
			Key.ClearValue = {FloatKey(Clear.DSValue.Depth), Clear.DSValue.Stencil};
			break;
		case EClearBinding::None:
			break;
		}
		return Key;
	}
} // namespace Durin::RDGPrivate
