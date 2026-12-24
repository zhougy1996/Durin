#pragma once

#include "RDG/RDGParameterStruct.h"

namespace Durin::VulkanRHI
{
	template<typename S, typename M>
	constexpr auto GraphicsInput(const char* Name, uint32 Offset)
	{
		return MakeRDGTextureSRVMetadata<S, M, ERDGPassType::Graphics>(Name, Offset);
	}

	BEGIN_RDG_PARAMETERS(FSharedRasterParameters)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef), GraphicsInput)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FSharedRasterParameters)

	BEGIN_RDG_PARAMETERS(FSharedComputeParameters)
		RDG_PARAMETER_FIELD(Input, (FRDGTextureSRVRef), MakeRDGComputeTextureSRVMetadata)
		RDG_PARAMETER_FIELD(Output, (FRDGTextureUAVRef), MakeRDGComputeTextureUAVMetadata, ERDGUse::Write, true)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FSharedComputeParameters)
}
