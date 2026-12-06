#pragma once

#include "Materials/MaterialInterface.h"

namespace Durin
{
	struct FMaterialProxyTestAccess
	{
		static auto LocalCompilingShaderMapId(const DMaterialInterface& Material) -> uint64
		{
			for (const auto& Resource : Material.CompilationState.Resources)
				if (Resource->Configuration == Material.GetRenderingConfiguration())
					return Resource->GetGameThreadCompilingShaderMapId();
			return 0;
		}

		static auto LocalResourceCount(const DMaterialInterface& Material) -> size_t
		{
			return Material.CompilationState.Resources.size();
		}
	};
}
