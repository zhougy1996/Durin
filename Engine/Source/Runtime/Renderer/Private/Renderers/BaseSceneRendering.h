#pragma once

#include "CoreMinimal.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/BasePassRendering.h"
#include "Renderers/ScreenPassTexture.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "IRendererModule.h"

#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FInstanceCullingCapture;
	struct FSceneView;
	class FSceneColorTiming;
	struct FMeshDrawCommandPassSet;
	class FStaticMeshRenderer;

	BEGIN_RDG_PARAMETERS(FBaseScenePassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(BasePass, (TRDGUniformBufferRef<FBasePassUniformParameters>), MakeBasePassUniformMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FSceneColorGraphOutput final
	{
		FScreenPassTexture Color;
		FRDGTextureRef Depth = nullptr;
	};

	struct FBaseSceneFeatureInputs final
	{
		const FSceneView& View;
		FViewUniformBufferRef ViewUniform;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniform;
		TRDGUniformBufferRef<FBasePassUniformParameters> BasePass;
		const FSceneColorTiming& Timing;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		FStaticMeshRenderer& StaticMeshes;
		FMeshDrawCommandPassSet& MeshPasses;
		bool bDeferredSceneColor = false;
		FInstanceCullingCapture* Capture = nullptr;
	};

	inline constexpr std::string_view BaseScenePassName = "Scene.Forward";
	inline constexpr std::string_view HybridBootstrapPassName = "Scene.HybridBootstrap";
	auto AddBaseScenePass(FRDGBuilder& Graph, const FBaseSceneFeatureInputs& Inputs)
		-> std::expected<FSceneColorGraphOutput, ERenderViewResult>;
} // namespace Durin
