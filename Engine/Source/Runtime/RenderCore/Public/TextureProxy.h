#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "RHIFwd.h"

namespace Durin
{
	enum class ETextureProxy : uint8 { Color, Normal, DataMask, Cube, Count };

	// Shared for the lifetime of this rendering thread. Only for pending asset loads.
	RENDERCORE_API auto GetTextureProxy_RenderThread(FRHICommandListImmediate& Commands,
		ETextureProxy Kind) -> const FTextureRHIRef&;
}
