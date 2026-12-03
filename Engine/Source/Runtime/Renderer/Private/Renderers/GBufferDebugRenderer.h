#pragma once

#include "CoreMinimal.h"

#include "Renderers/SceneTextures.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FFullscreenGeometryResources;
	struct FSceneView;
	struct FGBufferPassResult;
	struct FSceneColorPassResult;
	enum class EGBufferDebugMode : uint8;

	struct FGBufferDebugPassInputs
	{
		const FSceneView& View;
		EGBufferDebugMode Mode;
		FSceneTextureExtent Extent;
		const FGBufferTextureHandles* GBuffer;
		std::optional<FRDGTextureHandle> DebugColor;
		FRDGTextureHandle Depth;
		FRDGTextureHandle Output;
		std::optional<TRDGValueHandle<FGBufferPassResult>> GBufferReady;
		std::optional<TRDGValueHandle<FSceneColorPassResult>> SceneReady;
	};

	class FGBufferDebugRenderer final
	{
	public:
		FGBufferDebugRenderer(
			FFullscreenGeometryResources& InFullscreenGeometry);
		~FGBufferDebugRenderer();
		static auto DescribeTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;

		auto AddPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			std::string_view Name, const FGBufferDebugPassInputs& Inputs) -> TRDGValueHandle<FGBufferPassResult>;
		auto ReleaseResources_RenderThread() -> void;
		auto EnsureResources_RenderThread(FRHICommandListImmediate& CommandList, bool bPrecachePipeline = false) -> bool;

	private:
		struct FState;
		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
