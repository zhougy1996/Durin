#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"
#include "Rendering/ViewportDisplaySource.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin::Mona
{
	struct FSurfaceVertex
	{
		FVector2f Position;
		FVector2f UV;
		uint32 Color;
		float IsText;
	};

	struct FSurfaceBatch
	{
		uint32 First;
		uint32 Count;
		std::array<int32, 4> Scissor;
		FTextureRHIRef Texture;
		std::shared_ptr<FViewportOutputReceipt> Receipt;
		std::shared_ptr<const FMonaTextMask> Text{};
	};

	// Only resolved resources and values cross the render command boundary.
	struct FSurfacePacket
	{
		FVector2f Pixels;
		std::vector<FSurfaceVertex> Vertices;
		std::vector<FSurfaceBatch> Batches;
		// Optional diagnostics copied with the packet across thread boundaries.
		uint64 SurfaceId = 0, Generation = 0;
		double PrepareMilliseconds = 0;
		bool Reused = false;
	};

	MONA_API auto PrepareSurfacePacket(const FMonaPaintList& Paint, FVector2f Logical, FVector2f Pixels) -> FSurfacePacket;
}
