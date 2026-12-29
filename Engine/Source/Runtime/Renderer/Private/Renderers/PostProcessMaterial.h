#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "Renderers/ScreenPassTexture.h"
#include "SceneView.h"

namespace Durin
{
	struct FPostProcessMaterialInputs;
	class FRHICommandListImmediate;
	struct FPreparedPostProcessMaterial;
	struct FSceneView;
	namespace RendererPrivate { struct FScreenPassViewInfo; }

	auto TryCreatePostProcessIntermediate(FRDGBuilder& Graph, const char* Name,
		FIntPoint Extent, EPixelFormat Format) -> FRDGTextureRef;

	using FPostProcessMaterialChain = std::vector<std::shared_ptr<const FPreparedPostProcessMaterial>>;
	RENDERER_API auto GetPostProcessMaterialChain(const FSceneView& View, EBlendableLocation Location)
		-> std::vector<FPostProcessMaterialPass>;
	RENDERER_API auto AddPostProcessMaterialChain(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const RendererPrivate::FScreenPassViewInfo& Screen, const FSceneView& View, FPostProcessMaterialInputs Inputs,
		const FPostProcessMaterialChain& Chain) -> FScreenPassTexture;

	// An unavailable draw is distinct from a successful identity effect.
	RENDERER_API auto AddPostProcessMaterialPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const RendererPrivate::FScreenPassViewInfo& Screen, const FSceneView& View, const FPostProcessMaterialInputs& Inputs,
		std::shared_ptr<const FPreparedPostProcessMaterial> Material) -> std::expected<FScreenPassTexture, std::string>;
}
