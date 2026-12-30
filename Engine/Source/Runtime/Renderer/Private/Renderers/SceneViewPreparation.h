#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "Renderers/ViewUniformBuffer.h"
#include "IRendererModule.h"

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
	// Returns true when the view follows the running clock.
	auto ResolveMaterialTime(FSceneView& View) -> bool;
	auto SetViewportAndScissor(FRHICommandList& Commands, const FSceneViewRect& Rect, float MinDepth = 0.f, float MaxDepth = 1.f) -> void;

	auto PrepareDirectViewUniform(FRHICommandListImmediate& Commands, const FSceneView& View) -> FRHIUniformBufferRange;
}
