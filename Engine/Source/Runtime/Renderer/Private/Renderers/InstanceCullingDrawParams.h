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

	// CPU and GPU writes occupy disjoint intervals of the same view-local slice.
	struct FInstanceIdShaderParameters
	{
#define INSTANCE_CULLING_DRAW_OFFSET(Name)
#define INSTANCE_CULLING_ID_SRV(Name) FRDGBufferSRVRef Name = nullptr;
#include "Material/InstanceCullingStaticSlot.inl"
#undef INSTANCE_CULLING_ID_SRV
#undef INSTANCE_CULLING_DRAW_OFFSET
		RENDERER_API static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};
	struct FInstanceCullingDrawParams
	{
		TRDGUniformBufferRef<FGPUSceneResourceParameters> Scene;
		// Slot 1 is used only when a mixed pass exceeds one storage descriptor.
		std::array<TRDGUniformBufferRef<FInstanceIdShaderParameters>, 2> InstanceIds;
		auto GetInstanceIds(bool bGenerated) const
		{
			return InstanceIds[!bGenerated && InstanceIds[1].operator->() ? 1 : 0];
		}
		FRDGBufferParameter DrawIndirectArgsBuffer;
		RENDERER_API void SetInstanceIds(FRDGBuilder& Graph, FRDGBufferParameter Buffer);
		RENDERER_API static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

}
