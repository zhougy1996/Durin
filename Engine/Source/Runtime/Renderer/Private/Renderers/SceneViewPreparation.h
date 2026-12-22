#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "Renderers/ViewUniformBuffer.h"
#include "IRendererModule.h"
#include "RenderPipelineCreation.h"

namespace Durin
{
	struct FSceneView;
	struct FSceneViewRect;
	struct FSceneViewRenderOptions;
	class FRHICommandList;
	class FRHICommandListImmediate;
	struct FRHIUniformBufferRange;
} // namespace Durin

namespace Durin::RendererPrivate
{
	auto SetViewportAndScissor(FRHICommandList& Commands, const FSceneViewRect& Rect) -> void;

	auto PrepareDirectViewUniform(FRHICommandListImmediate& Commands, const FSceneView& View) -> FRHIUniformBufferRange;
}
