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
		auto Desc = Filter == ETextureFilter::Nearest ? FRHISamplerDesc::PointRepeat() : FRHISamplerDesc::LinearRepeat();
		if (Filter == ETextureFilter::Bilinear) Desc.MipmapMode = ESamplerMipmapMode::Nearest;
		Desc.AddressU = ToSamplerAddress(X);
		Desc.AddressV = ToSamplerAddress(Y);
		Desc.AddressW = ToSamplerAddress(Z);
		return Desc;
	}
}
