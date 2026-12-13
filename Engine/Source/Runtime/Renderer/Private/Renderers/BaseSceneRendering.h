#pragma once

#include "CoreMinimal.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/BasePassRendering.h"
#include "Renderers/ScreenPassTexture.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/MeshPipelineDescription.h"


#include "IRendererModule.h"

#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FViewInfo;
	struct FResolvedSceneResources;
	class FStaticMeshRenderer;
	struct FPreparedReceiverGeometry;

	struct FSceneGeometryRecordInputs final
	{
		const FViewInfo& View;
		const FPreparedReceiverGeometry& Receiver;
		const FInstanceCullingDrawParams* MeshPassParameters = nullptr;
	};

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
		FSceneGeometryRecordInputs Record;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		FStaticMeshRenderer& StaticMeshes;
		FResolvedSceneResources& Resolved;
		bool bDeferredSceneColor = false;
	};

	inline constexpr std::string_view BaseScenePassName = "Scene.Forward";
	inline constexpr std::string_view HybridBootstrapPassName = "Scene.HybridBootstrap";
	auto AddBaseScenePass(FRDGBuilder& Graph, const FBaseSceneFeatureInputs& Inputs)
		-> std::expected<FSceneColorGraphOutput, ERenderViewResult>;
} // namespace Durin
