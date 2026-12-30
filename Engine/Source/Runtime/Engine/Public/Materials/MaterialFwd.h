#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

namespace Durin
{
	inline constexpr uint32 MaterialMaximumParentDepth = 64;
	using FMaterialPSOPrecacheRequestID = uint64;
	class DMaterialInterface;
	class DTexture;
	class DTextureCube;

	class FMaterialRenderProxy;
	struct FMaterialRenderProxyDeleter
	{
		ENGINE_API void operator()(FMaterialRenderProxy* Proxy) const;
	};
	using FMaterialRenderProxyOwner = std::unique_ptr<FMaterialRenderProxy, FMaterialRenderProxyDeleter>;

	struct FMaterialParameterCollectionLayout;
	class FMaterialParameterValue;
	struct FMaterialParameterMetadata;
	struct FMaterialParameterInfo;
	struct FMaterialParameterKey;
	struct FMaterialStaticProperties;
	class FMaterialShaderMap;
	struct FMaterial;
	struct FMaterialResource;
}
