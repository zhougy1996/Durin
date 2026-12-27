#pragma once

#include "RDG/RDGParameterStruct.h"

namespace Durin::VulkanRHI
{
	BEGIN_RDG_PARAMETERS(FSharedRasterParameters)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef), MakeRDGTextureSRVMetadata)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FSharedRasterParameters)

	BEGIN_RDG_PARAMETERS(FSharedComputeParameters)
		RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef), MakeRDGTextureSRVMetadata)
		RDG_PARAMETER_FIELD(Output, (FRDGTextureUAVRef), MakeRDGTextureUAVMetadata, ERDGUse::Write, true)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FSharedComputeParameters)
}
