#pragma once

#include "DurinEdAPI.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameterValues.h"
#include "DObject/WeakObjectPtr.h"

namespace Durin
{
	struct FThumbnailMaterialSnapshot
	{
		std::shared_ptr<const FMaterialShaderMap> Program;
		FMaterialInstanceParameterSet Parameters;
		FMaterialStaticProperties Properties;
		std::vector<std::pair<FWeakObjectPtr, FTextureRHIRef>> Textures;
		auto operator==(const FThumbnailMaterialSnapshot&) const -> bool = default;
	};

	// An empty snapshot means the preview material still has work in flight.
	DURINED_API auto QueryMaterialThumbnailReadiness(DMaterialInterface& Asset)
		-> std::expected<std::optional<FThumbnailMaterialSnapshot>, std::string>;
}
