#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/ScreenPassTypes.h"
#include "Renderers/SceneTextures.h"

namespace Durin
{
	struct FViewInfo;
	class FFullscreenGeometryResources;
	struct FPreparedStaticMeshView;
	struct FResolvedSceneResources;
	class FWaterSnapshotFragmentShader;
	class FWaterReflectionFragmentShader;

	using FPreparedWaterSnapshot = RendererPrivate::TPreparedFullscreenPass<FWaterSnapshotFragmentShader>;
	using FPreparedWaterReflection = RendererPrivate::TPreparedFullscreenPass<FWaterReflectionFragmentShader>;

	auto PrepareSingleLayerWaterResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
		const FPreparedStaticMeshView& Meshes, FResolvedSceneResources& Resolved,
		bool bEnableReflections) -> bool;

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FViewInfo& View,
		const FFullscreenGeometryResources& Geometry, FSceneTextureExtent Extent) -> void;
}
