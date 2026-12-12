#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/ScreenPassTypes.h"
#include "Renderers/SceneTextures.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	struct FSceneColorGraphOutput;
	struct FSceneView;
	struct FPreparedStaticMeshView;
	struct FResolvedSceneResources;
	struct FSceneEnvironmentInputs;
	enum class EWaterVolumeReadback : uint8;
	class FWaterSnapshotFragmentShader;
	class FWaterReflectionFragmentShader;

	using FPreparedWaterSnapshot = RendererPrivate::TPreparedFullscreenPass<FWaterSnapshotFragmentShader>;
	using FPreparedWaterReflection = RendererPrivate::TPreparedFullscreenPass<FWaterReflectionFragmentShader>;

	auto PrepareSingleLayerWaterResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
		const FPreparedStaticMeshView& Meshes, FResolvedSceneResources& Resolved,
		bool bEnableReflections) -> bool;

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FSceneView& View,
		const FSceneColorGraphOutput& Base,
		const FResolvedSceneResources& Resolved, const FFullscreenGeometryResources& Geometry,
		const FSceneEnvironmentInputs& Environment, FRDGTextureRef DirectionalShadow,
		FSceneTextureExtent Extent, EWaterVolumeReadback Readback) -> void;
}
