#pragma once

#include "CoreMinimal.h"
#include "Rendering/MonaRHIRenderer.h"

#include "MonaRHIRendererAPI.h"
#include "MonaFwd.h"
#include "Rendering/MonaResourceBindings.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Rendering/ViewportPresentation.h"

namespace Durin::Mona
{
	struct FSurfaceBuffers
	{
		FBufferRHIRef Quads;
		std::shared_ptr<const std::vector<FMonaQuadInstance>> UploadedInstances;
		auto UpdateInstances(FRHICommandListImmediate& Cmd, const FMonaBatchData& Batch) -> void;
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
	class FMonaRHIRenderingPolicy
	{
	public:
		// Leaves the target in color attachment state for presentation or readback.
		MONARHIRENDERER_API static auto DrawElements(FRHICommandListImmediate& Cmd, FRHITexture* Back, FSurfaceResources& Resources,
			FSurfaceBuffers& Buffers, const FMonaSurfaceSubmission& Submission, ERHIAccess Before, FConsumedViewportOutputs& Outputs) -> bool;
	};

	MONARHIRENDERER_API auto CreateSurfaceResources(FPrepareSurfaceShaders Prepare) -> std::shared_ptr<FSurfaceResources>;
	auto SubmitSurface(std::shared_ptr<FSurfaceResources> Resources, std::shared_ptr<FSurfaceBuffers> Buffers, FViewportRHIRef Target, FMonaSurfaceSubmission Submission) -> void;
}
