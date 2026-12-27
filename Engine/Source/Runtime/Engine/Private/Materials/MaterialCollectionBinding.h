#pragma once

#if DURIN_WITH_EDITOR
#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin { class DMaterialInterface; }

namespace Durin::MaterialBuildPrivate
{
	// Cook binds the captured defaults. Rendering resolves the current owner's defaults,
	// including resident hits that have no graph capture.
	ENGINE_API auto BindCompiledCollections(const FMaterialShaderMap& Map,
		std::span<const FMaterialParameterCollectionLayout> Captured, const DMaterialInterface* Owner)
		-> std::expected<std::vector<FMaterialParameterCollectionLayout>, std::string>;
}
#endif
