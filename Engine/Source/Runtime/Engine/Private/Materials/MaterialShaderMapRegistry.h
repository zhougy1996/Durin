#pragma once

#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	// Only finalized maps are visible here. The registry never keeps a map alive.
	struct FMaterialShaderMapRegistry
	{
		static auto Find(FMaterialShaderMapId Id) -> std::shared_ptr<const FMaterialShaderMap>;
		static auto Register(std::shared_ptr<const FMaterialShaderMap> Map) -> std::shared_ptr<const FMaterialShaderMap>;
		static auto Clear() -> void;
	};
}
