#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/SceneTextures.h"

namespace Durin
{
	namespace RendererPrivate { struct FScreenPassViewInfo; }

	struct FSingleLayerWaterPassInputs
	{
		const FSceneView& View;
		FViewUniformBufferRef ViewUniform;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniform;
		TRDGUniformBufferRef<FBasePassUniformParameters> BasePass;
		FMeshDrawCommandPassSet& MeshPasses;
		const FSceneColorGraphOutput& SceneColor;
		FSceneTextureExtent Extent;
		bool bEnableReflections;
		const FRHIUniformBufferRange& Lighting;
	};

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const RendererPrivate::FScreenPassViewInfo& Screen, const FSingleLayerWaterPassInputs& Inputs) -> bool;
}
