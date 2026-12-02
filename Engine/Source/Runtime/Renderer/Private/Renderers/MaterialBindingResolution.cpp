#include "Renderers/MaterialBindingResolution.h"

#include "CoreGlobals.h"

namespace Durin::RendererPrivate
{
	auto IsPreparedMaterialReady(
		const FMaterialRenderData& Material,
		std::string_view DiagnosticResource
	) -> bool
	{
		if (Material.IsReadyForRendering())
			return true;

		DURIN_ERROR("Renderer material binding failed: context={}, identity=prepared-material, pending={}",
			DiagnosticResource, Material.bPending);
		return false;
	}

}
