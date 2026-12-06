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
	struct FGBufferTextures final
	{
		std::array<FRDGTextureRef, 3> Colors{};
		FRDGTextureRef ModelData = nullptr;
	};

	// Shared allocations for all views in one scene render graph.
	struct FSceneTextures final
	{
		FSceneTextureExtent Extent;
		FRDGTextureRef Color = nullptr;
		FRDGTextureRef Depth = nullptr;
		std::optional<FGBufferTextures> GBuffer;
	};
} // namespace Durin
