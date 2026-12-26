#pragma once

#include "CoreMinimal.h"
#include "RHICapabilities.h"
#include "RHIResources.h"

namespace Durin
{
	// Apply the published envelope after structural validation. Backends still
	// qualify the exact format, sample count and usages before allocation.
	inline auto ResolveTextureDimension(const FRHITextureDesc& Desc, const FRHICapabilities& Caps)
		-> std::expected<ERHITextureDimensionFlags, std::string_view>
	{
		using Shape = ERHITextureDimensionFlags;
		Shape Dimension;
		uint32 Limit;
		switch (Desc.Dimension)
		{
		case ETextureDimension::Texture2D:
			Dimension = Shape::Texture2D;
			Limit = Caps.MaxTextureDimension2D;
			break;
		case ETextureDimension::Texture2DArray:
			Dimension = Shape::Texture2DArray;
			Limit = Caps.MaxTextureDimension2D;
			break;
		case ETextureDimension::Texture3D:
			Dimension = Shape::Texture3D;
			Limit = Caps.MaxTextureDimension3D;
			break;
		case ETextureDimension::TextureCube:
			Dimension = Shape::TextureCube;
			Limit = Caps.MaxTextureDimensionCube;
			break;
		case ETextureDimension::TextureCubeArray:
			Dimension = Shape::TextureCubeArray;
			Limit = Caps.MaxTextureDimensionCube;
			break;
		default: return std::unexpected("invalid texture dimension");
		}
		if (!EnumHasAnyFlags(Caps.SupportedTextureDimensions, Dimension))
			return std::unexpected("unsupported texture dimension");
		if (uint32(Desc.Extent.x) > Limit || uint32(Desc.Extent.y) > Limit || Desc.Depth > Limit)
			return std::unexpected("texture extent exceeds device limit");
		// ArraySize is always a physical layer count, including individual cube faces.
		if (Desc.ArraySize > Caps.MaxTextureArrayLayers)
			return std::unexpected("array layer limit exceeded");
		return Dimension;
	}
}
