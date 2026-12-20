#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"
#include "RHIResources.h"

namespace Durin::TexturePrivate
{
	inline auto ToSamplerAddress(ETextureAddress Address) -> ESamplerAddressMode
	{
		switch (Address)
		{
		case ETextureAddress::Clamp: return ESamplerAddressMode::ClampToEdge;
		case ETextureAddress::Mirror: return ESamplerAddressMode::MirroredRepeat;
		default: return ESamplerAddressMode::Repeat;
		}
	}

	inline auto MakeSamplerDesc(ETextureFilter Filter, ETextureAddress X, ETextureAddress Y,
		ETextureAddress Z) -> FRHISamplerDesc
	{
		// Default uses trilinear filtering until device profiles select a texture LOD group.
		const bool Point = Filter == ETextureFilter::Nearest || Filter == ETextureFilter::NearestNoMip
			|| Filter == ETextureFilter::NearestMipmapLinear;
		auto Desc = Point ? FRHISamplerDesc::PointRepeat() : FRHISamplerDesc::LinearRepeat();
		if (Filter == ETextureFilter::Bilinear || Filter == ETextureFilter::LinearNoMip) Desc.MipmapMode = ESamplerMipmapMode::Nearest;
		if (Filter == ETextureFilter::NearestMipmapLinear) Desc.MipmapMode = ESamplerMipmapMode::Linear;
		if (Filter == ETextureFilter::NearestNoMip || Filter == ETextureFilter::LinearNoMip) Desc.MaxLod = 0.0f;
		Desc.AddressU = ToSamplerAddress(X);
		Desc.AddressV = ToSamplerAddress(Y);
		Desc.AddressW = ToSamplerAddress(Z);
		return Desc;
	}
}
