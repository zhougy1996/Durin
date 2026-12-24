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

	// The draw selects one stream for this shader slot. A compacted stream is produced by the graph.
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
		enum EInstanceIdStream : uint32 { Direct, Visible, StreamCount };
		std::array<TRDGUniformBufferRef<FInstanceIdShaderParameters>, StreamCount> InstanceIds;
		FRDGBufferParameter DrawIndirectArgsBuffer;
		uint32 InstanceDataByteOffset = 0;
		uint64 IndirectArgsByteOffset = 0;
		RENDERER_API void SetDirectInstanceIds(FRDGBuilder& Graph, FRDGBufferRef Buffer);
		RENDERER_API static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

}
