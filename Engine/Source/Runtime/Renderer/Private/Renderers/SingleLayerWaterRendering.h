#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/ScreenPassTypes.h"
#include "Renderers/SceneTextures.h"

namespace Durin
{
	struct FViewInfo;
	class FFullscreenGeometryResources;
	struct FSceneColorGraphOutput;
	struct FPreparedStaticMeshView;
	struct FResolvedSceneResources;
	struct FSceneEnvironmentInputs;
	class FWaterSnapshotFragmentShader;
	class FWaterReflectionFragmentShader;

	using FPreparedWaterSnapshot = RendererPrivate::TPreparedFullscreenPass<FWaterSnapshotFragmentShader>;
	using FPreparedWaterReflection = RendererPrivate::TPreparedFullscreenPass<FWaterReflectionFragmentShader>;

	auto PrepareSingleLayerWaterResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
		const FPreparedStaticMeshView& Meshes, FResolvedSceneResources& Resolved,
		bool bEnableReflections) -> bool;

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FViewInfo& View,
		const FSceneColorGraphOutput& Base,
		const FResolvedSceneResources& Resolved, const FFullscreenGeometryResources& Geometry,
		const FSceneEnvironmentInputs& Environment,
		FSceneTextureExtent Extent) -> void;
}
