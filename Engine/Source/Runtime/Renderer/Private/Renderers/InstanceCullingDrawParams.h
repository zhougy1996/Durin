#pragma once

#include "CoreMinimal.h"
#include "GPUScene.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	template<typename P, typename T>
	constexpr auto MakeMeshShaderBufferReadMetadata(const char* Name, uint32 Offset, const char* BindingName = nullptr)
	{
		return WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<P, T, FRDGBufferSRVRef>(
			Name, Offset, ERDGParameterMemberKind::BufferSRV, ERDGResourceKind::Buffer,
			ERDGParameterRangeKind::BufferBytes, ERDGUse::Read, ERHIAccess::GraphicsShaderRead),
			ERHIBindingType::BufferSRV, BindingName);
	}

	struct FInstanceCullingDrawParams
	{
		TRDGUniformBufferRef<FGPUSceneResourceParameters> Scene;
		FRDGBufferParameter InstanceIds;
		FRDGBufferParameter DrawIndirectArgsBuffer;
		// Resource bindings freeze at submission. Merge fills only the unbound CPU result.
		struct FResult
		{
			FRDGBufferInterval InstanceData;
			FRDGBufferInterval IndirectArgs;
		};
		FResult Result;
		RENDERER_API static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

}
