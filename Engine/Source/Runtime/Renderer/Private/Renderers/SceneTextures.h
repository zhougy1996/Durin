#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"

namespace Durin
{
	struct FSceneTextureExtent final
	{
		uint32 Width = 0;
		uint32 Height = 0;
	};

	enum class EGBufferLayout : uint8 { Default, WithModelData };

	// The three GBuffer color attachments are declared and consumed as one set.
	struct FGBufferTextureHandles final
	{
		std::array<FRDGTextureHandle, 3> Colors;
		std::optional<FRDGTextureHandle> ModelData;
	};

	// Shared allocations for all views in one scene render graph.
	struct FSceneTextures final
	{
		FSceneTextureExtent Extent;
		FRDGTextureHandle Color, Depth;
		std::optional<FGBufferTextureHandles> GBuffer;
	};
} // namespace Durin
