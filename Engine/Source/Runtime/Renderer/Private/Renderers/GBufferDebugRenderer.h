#pragma once

#include "CoreMinimal.h"

#include "Renderers/SceneTextures.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FFullscreenGeometryResources;
	struct FSceneView;
	struct FSceneColorPassResult;
	enum class EGBufferDebugMode : uint8;

	struct FGBufferDebugPassInputs
	{
		const FSceneView& View;
		EGBufferDebugMode Mode;
		FSceneTextureExtent Extent;
		const FGBufferTextures* GBuffer;
		FRDGTextureRef DebugColor = nullptr;
		FRDGTextureRef Depth = nullptr;
		bool bFailUniform = false;
		TRDGValueHandle<FSceneColorPassResult> SceneReady;
	};

	class FGBufferDebugRenderer final
	{
	public:
		FGBufferDebugRenderer(
			FFullscreenGeometryResources& InFullscreenGeometry);
		~FGBufferDebugRenderer();
		static auto UsesBasePassColor(EGBufferDebugMode Mode) -> bool;

		auto AddPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			std::string_view Name, const FGBufferDebugPassInputs& Inputs) -> FRDGTextureRef;
		auto ReleaseResources_RenderThread() -> void;
		auto EnsureResources_RenderThread(FRHICommandListImmediate& CommandList, bool bPrecachePipeline = false) -> bool;

	private:
		struct FState;
		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
