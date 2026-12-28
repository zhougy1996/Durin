#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	enum class EMeshBasePass : uint8 { Opaque, Masked, Translucent };
}

namespace Durin::RendererPrivate
{
	// Contiguous range in the final visible command list.
	struct FMeshDrawCommandRun
	{
		uint32 FirstCommand = 0;
		uint32 NumCommands = 0;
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
