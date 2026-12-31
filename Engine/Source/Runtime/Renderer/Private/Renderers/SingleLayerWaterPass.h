#pragma once

#include "Renderers/RendererUniformBufferSlots.h"
#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	struct FSingleLayerWaterPassUniformParameters
	{
		struct alignas(16) FWaterViewUniform
		{
			std::array<FVector4f, 4> Projection;
			FVector4f DepthParameters;
		};
		FRDGTextureSRVRef WaterBackgroundColor = nullptr;
		FRDGTextureSRVRef WaterBackgroundDepth = nullptr;
		FRDGTextureSRVRef WaterCoverage = nullptr;
		FWaterViewUniform WaterView{};

		static constexpr auto StaticSlot = RendererUniformSlots["SingleLayerWater"];
		static constexpr auto GetUniformMembers()
		{
			using P = FSingleLayerWaterPassUniformParameters;
			return std::array{
				RDG_MEMBER(P, WaterBackgroundColor),
				RDG_MEMBER(P, WaterBackgroundDepth),
				RDG_MEMBER(P, WaterCoverage),
				RDG_UNIFORM_CONSTANTS(P, WaterView)};
		}

		static auto GetStructMetadata() -> const FShaderParametersMetadata*;
	};

	using FWaterPassUniformBufferRef = TRDGUniformBufferRef<FSingleLayerWaterPassUniformParameters>;
}
