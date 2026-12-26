#pragma once

#include "CoreMinimal.h"

#include "Application/MonaApplication.h"
#include "Rendering/MonaSurface.h"
#include "Rendering/ViewportPresentation.h"

namespace Durin::Mona
{
	struct FSurfaceBuffers
	{
		std::array<FBufferRHIRef, FrameInFlight> Quads;
		FSurfaceImageCache Images;
		struct FRun
		{
			FTextureRHIRef Texture;
			uint32 Revision = 0;
			uint32 RowStart = 0;
			bool bVisible = false;
		};
		std::unordered_map<std::shared_ptr<const FMonaTextMask>, FRun> Textures;
	};
	auto CreateSurfaceBuffers() -> std::shared_ptr<FSurfaceBuffers>;
	// Leaves the target in color attachment state for presentation or readback.
	MONA_API auto DrawSurface(FRHICommandListImmediate& Cmd, FRHITexture* Back, FSurfaceResources& Resources,
		FSurfaceBuffers& Buffers, FSurfacePacket& Packet, ERHIAccess Before, FConsumedViewportOutputs& Outputs) -> bool;
	MONA_API auto CreateSurfaceResources(FPrepareSurfaceShaders Prepare) -> std::shared_ptr<FSurfaceResources>;
	auto SubmitSurface(std::shared_ptr<FSurfaceResources> Resources, std::shared_ptr<FSurfaceBuffers> Buffers, FViewportRHIRef Target, FSurfacePacket Packet) -> void;
}
