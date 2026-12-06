#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/BaseSceneRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FStaticMeshRenderer;
	struct FSceneRenderTelemetry;

	BEGIN_RDG_PARAMETERS(FSceneColorPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(LocalLights, (FRDGBufferSRVRef), MakeMeshShaderBufferReadMetadata)
		RDG_PARAMETER_FIELD(SceneColorOutput, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
		RDG_PARAMETER_FIELD(SceneDepthOutput, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FSceneColorPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(BaseScene, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Resources, (FSceneColorPassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FSceneColorFeatureInputs final
	{
		FSceneGeometryRecordInputs Record;
		const FSceneColorGraphOutput& BaseScene;
		FStaticMeshRenderer& StaticMeshes;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		bool bDeferredSceneColor;
		ESceneRasterFailure Failure = ESceneRasterFailure::None;
	};

	inline constexpr std::string_view SceneColorPassName = "Scene.Color";
	auto AddSceneColorPasses(FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs)
		-> FSceneColorGraphOutput;
} // namespace Durin
