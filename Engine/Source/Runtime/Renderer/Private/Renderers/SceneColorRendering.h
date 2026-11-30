#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/BaseSceneRendering.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FStaticMeshRenderer;
	struct FSceneRenderTelemetry;

	struct FSceneColorPassResources final
	{
		FInstanceCullingDrawParams InstanceCulling;
		std::optional<FRDGBufferAccess> LocalLights;
		std::optional<FRDGColorAttachmentBinding> SceneColorOutput;
		std::optional<FRDGDepthStencilAttachmentBinding> SceneDepthOutput;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FSceneColorPassParameters final
	{
		TRDGValueRead<FSceneColorPassResult> BaseScene;
		TRDGValueWrite<FSceneColorPassResult> Completion;
		FSceneColorPassResources Resources;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FSceneColorFeatureInputs final
	{
		FSceneGeometryRecordInputs Record;
		const FSceneColorGraphOutput& BaseScene;
		FStaticMeshRenderer& StaticMeshes;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		const FSceneFeatureDecision& DeferredFeature;
		ESceneRasterFailure Failure = ESceneRasterFailure::None;
	};

	inline constexpr std::string_view SceneColorPassName = "Scene.Color";
	auto AddSceneColorPasses(FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs)
		-> FSceneColorGraphOutput;
} // namespace Durin
