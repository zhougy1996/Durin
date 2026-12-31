#pragma once

#include "RDG/RDGParameterStruct.h"

namespace Durin::VulkanRHI
{
	BEGIN_RDG_PARAMETERS(FSharedRasterParameters)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots))
		RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef))
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FSharedRasterParameters)

	BEGIN_RDG_PARAMETERS(FSharedComputeParameters)
		RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef))
		RDG_PARAMETER_FIELD(Output, (FRDGTextureUAVRef), ERHIAccess::None, true)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FSharedComputeParameters)
}
