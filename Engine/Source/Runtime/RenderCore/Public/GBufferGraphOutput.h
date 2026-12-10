#pragma once

#include "RDG/RDGDefinitions.h"

namespace Durin
{
	// The three GBuffer color attachments are declared and consumed as one set.
	struct FGBufferTextures final
	{
		std::array<FRDGTextureRef, 3> Colors{};
		FRDGTextureRef ModelData = nullptr;
	};

	struct FGBufferGraphOutput final
	{
		bool bHasDrawCommands = false;
		std::optional<FGBufferTextures> Textures;
		FRDGTextureRef Depth = nullptr;
		FRDGTextureRef BasePassColor = nullptr;
		FRDGTextureRef BasePassDebug = nullptr;
	};
} // namespace Durin
