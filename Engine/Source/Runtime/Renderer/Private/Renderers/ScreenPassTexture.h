#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"

namespace Durin
{
	// ScreenPass-style ownership: graph identity and active rectangle travel together.
	struct FScreenPassTexture
	{
		FRDGTextureRef Texture = nullptr;
		FIntPoint ViewMin{0, 0};
		FIntPoint ViewSize{0, 0};
	};
} // namespace Durin
