#pragma once

#include "CoreMinimal.h"

#include "Application/MonaApplication.h"
#include "Rendering/MonaSurface.h"

namespace Durin::Mona
{
	struct FSurfaceBuffers
	{
		std::array<FBufferRHIRef, FrameInFlight> Vertices;
		struct FRun
		{
			FTextureRHIRef Texture;
			bool bVisible = false;
		};
		std::unordered_map<std::shared_ptr<const FMonaTextMask>, FRun> Textures;
	};
	auto CreateSurfaceResources(FPrepareSurfaceShaders Prepare) -> std::shared_ptr<FSurfaceResources>;
	auto SubmitSurface(std::shared_ptr<FSurfaceResources> Resources, std::shared_ptr<FSurfaceBuffers> Buffers, FViewportRHIRef Target, FSurfacePacket Packet) -> void;
}
