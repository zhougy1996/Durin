#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProperties.h"

namespace Durin
{
	struct FMaterial;
	class FMaterialRenderProxy;
	class FMaterialShaderMap;

	// Shared by proxies using the same shader owner. Only the render thread mutates
	// membership and installed resources after publication.
	struct FMaterialRenderResources
	{
		const FMaterialCompilationConfiguration Configuration;
		const FMaterialStaticProperties ShaderProperties;
		std::array<std::shared_ptr<FMaterial>, SupportedMaterialFeatureLevels.size()> Resources;
		std::unordered_set<FMaterialRenderProxy*> Proxies;

		bool Accepts(const FMaterial& Resource, const FMaterialShaderMap* Map) const;
	};
}
