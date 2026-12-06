#pragma once

#include "Materials/MaterialInterface.h"

namespace Durin
{
	struct FMaterialProxyTestAccess
	{
		static auto LocalResourceCount(const DMaterialInterface& Material) -> size_t
		{
			return Material.CompilationState.Resources.size();
		}
	};
}
