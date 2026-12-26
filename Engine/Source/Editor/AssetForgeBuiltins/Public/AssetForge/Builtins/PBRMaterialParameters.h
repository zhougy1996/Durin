#pragma once

#include "CoreMinimal.h"

#include "AssetForgeBuiltinsAPI.h"
#include "Misc/Guid.h"

namespace Durin::AssetForge::Builtins
{
	namespace MaterialParameters
	{
		// Persistent identities belong to the standard template. Unknown names have no ID.
		ASSETFORGEBUILTINS_API auto GetPBRParameterId(FName Name) -> FGuid;

		// FName cannot be safely initialized before the name pool, so canonical names
		// are exposed as function-local constants rather than namespace globals.
		ASSETFORGEBUILTINS_API auto BaseColorName() -> const FName&;
		ASSETFORGEBUILTINS_API auto BaseColorTextureName() -> const FName&;
		ASSETFORGEBUILTINS_API auto OpacityName() -> const FName&;
		ASSETFORGEBUILTINS_API auto NormalName() -> const FName&;
		ASSETFORGEBUILTINS_API auto NormalTextureName() -> const FName&;
		ASSETFORGEBUILTINS_API auto MetallicName() -> const FName&;
		ASSETFORGEBUILTINS_API auto MetallicTextureName() -> const FName&;
		ASSETFORGEBUILTINS_API auto RoughnessName() -> const FName&;
		ASSETFORGEBUILTINS_API auto RoughnessTextureName() -> const FName&;
		ASSETFORGEBUILTINS_API auto AmbientOcclusionName() -> const FName&;
		ASSETFORGEBUILTINS_API auto AmbientOcclusionTextureName() -> const FName&;
		ASSETFORGEBUILTINS_API auto EmissiveName() -> const FName&;
		ASSETFORGEBUILTINS_API auto EmissiveTextureName() -> const FName&;
		ASSETFORGEBUILTINS_API auto OpacityTextureName() -> const FName&;
		ASSETFORGEBUILTINS_API auto OpacityMaskName() -> const FName&;
		ASSETFORGEBUILTINS_API auto OpacityMaskTextureName() -> const FName&;
	}
}
