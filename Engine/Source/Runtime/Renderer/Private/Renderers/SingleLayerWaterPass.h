#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FSceneInterface;

	struct FSingleLayerWaterPassUniformParameters
	{
		struct alignas(16) FWaterViewUniform
		{
			std::array<FVector4f, 4> Projection;
			FVector4f DepthParameters;
		};
		FRDGBufferSRVRef WaterData = nullptr;
		FRDGTextureSRVRef WaterBackgroundColor = nullptr;
		FRDGTextureSRVRef WaterBackgroundDepth = nullptr;
		FRDGTextureSRVRef WaterCoverage = nullptr;
		FWaterViewUniform WaterView{};
		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

	using FWaterPassUniformBufferRef = TRDGUniformBufferRef<FSingleLayerWaterPassUniformParameters>;

	template<typename P, typename T>
	auto MakeWaterPassUniformMetadata(const char* Name, uint32 Offset)
	{
		static_assert(std::is_same_v<T, FWaterPassUniformBufferRef>);
		return MakeRDGUniformBufferMetadata<FSingleLayerWaterPassUniformParameters>(Name, Offset);
	}

	auto CreateWaterDataUniformBuffer(FRDGBuilder& Graph, const FSceneInterface* Scene) -> FWaterPassUniformBufferRef;
}
