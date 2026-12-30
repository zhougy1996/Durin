#pragma once

#include "DurinEdAPI.h"
#include "Materials/MaterialInterface.h"

namespace Durin
{
	// False while the material or a referenced texture is still loading.
	DURINED_API auto QueryMaterialThumbnailReadiness(DMaterialInterface& Asset)
		-> std::expected<bool, std::string>;
}
