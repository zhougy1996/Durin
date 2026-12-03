#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/SceneColorRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FGBufferDebugRenderer;
	enum class EGBufferDebugMode : uint8;
	class FPostProcessRenderer;
	struct FPreparedPostProcess;
	struct FSceneRenderTelemetry;

	BEGIN_RDG_PARAMETERS(FPostProcessPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(Output, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
		RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(GBufferDebug, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(IsolatedDeferred, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(BasePassDebug, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(Bloom, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FPostProcessPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(OutputReady, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(DeferredLighting, (std::optional<TRDGValueRead<FIsolatedDeferredPassResult>>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(BasePassDebugCompletion, (std::optional<TRDGValueRead<FGBufferPassResult>>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(GBufferDebugCompletion, (std::optional<TRDGValueRead<FGBufferPassResult>>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(MaterialColor, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(Resources, (FPostProcessPassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FPostProcessFeatureInputs final
	{
		const FSceneView& View;
		EGBufferDebugMode GBufferDebugMode;
		const FSceneColorGraphOutput& SceneColor;
		const FGBufferGraphOutput& GBuffer;
		const FDeferredLightingGraphOutput& Deferred;
		FGBufferDebugRenderer& GBufferDebug;
		FPostProcessRenderer& Renderer;
		FSceneRenderTelemetry& Telemetry;
		FRDGTextureHandle Output;
		FSceneTextureExtent Extent;
		bool bGBufferDebug;
		TRDGValueHandle<FSceneColorPassResult> OutputReady;
		bool bPresentOutput;
		FPreparedPostProcess&& Draw;
	};

	inline constexpr std::string_view PostProcessPassName = "Scene.PostProcess";
	auto AddPostProcessPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPostProcessFeatureInputs& Inputs)
		-> FRDGPassHandle;
} // namespace Durin
