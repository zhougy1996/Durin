#pragma once

#include "CoreMinimal.h"

#include "Renderers/SceneTextures.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FFullscreenGeometryResources;
	struct FSceneView;
	enum class EGBufferDebugMode : uint8;

	struct FGBufferDebugPassInputs
	{
		const FSceneView& View;
		EGBufferDebugMode Mode;
		FSceneTextureExtent Extent;
		const FGBufferTextures* GBuffer;
		FRDGTextureRef DebugColor = nullptr;
		FRDGTextureRef Depth = nullptr;
	};

	auto UsesBasePassDebugColor(EGBufferDebugMode Mode) -> bool;
	auto PrepareGBufferDebug_RenderThread(FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry, bool bPrecachePipeline) -> bool;
	auto AddVisualizeGBufferPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry, std::string_view Name,
		const FGBufferDebugPassInputs& Inputs) -> FRDGTextureRef;
} // namespace Durin
