#pragma once

#include "CoreMinimal.h"

namespace Durin::RendererPrivate
{
	struct FMeshPipelineRasterOptions
	{
		bool bWireframe = false;
		bool bReverseCulling = false;
		bool bOrientationChanging = false;
	};

	struct FMeshPSOPrecacheVariant
	{
		FMeshPipelineRasterOptions Raster;
		bool bRequired = false;
	};

	enum class EMeshPipelinePass : uint8
	{
		Forward,
		SortedTranslucency,
		ShadowDepth,
		GBuffer,
		HitProxy,
		SingleLayerWater,
		SingleLayerWaterDepth,
		Sky,
		HybridSky,
		Num,
	};
	inline constexpr size_t MeshPassSlotCount = static_cast<size_t>(EMeshPipelinePass::Num);

	inline constexpr auto MeshPassMask(EMeshPipelinePass Pass) -> uint64
	{
		static_assert(MeshPassSlotCount <= 64);
		return uint64{1} << static_cast<uint32>(Pass);
	}
}
