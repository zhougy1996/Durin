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

	#define DURIN_POST_PROCESS_MATERIAL_OUTPUT(Field) \
		Field(Color, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(Applied, (std::optional<TRDGValueRead<bool>>), MakeRDGValueFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FPostProcessMaterialOutput, RENDERER_API, DURIN_POST_PROCESS_MATERIAL_OUTPUT);
	#undef DURIN_POST_PROCESS_MATERIAL_OUTPUT

	#define DURIN_POST_PROCESS_RESOURCES(Field) \
		Field(Output, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata) \
		Field(SceneColor, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(SceneDepth, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(GBufferDebugOutput, (std::optional<FRDGColorAttachmentParameter>), MakeRDGAttachmentMetadata, \
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead) \
		Field(GBuffer, (std::array<std::optional<FRDGTextureParameter>, 3>), MakeRDGTextureReadMetadata) \
		Field(IsolatedDeferred, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(BasePassDebug, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(Bloom, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FPostProcessPassResources, RENDERER_API, DURIN_POST_PROCESS_RESOURCES);
	#undef DURIN_POST_PROCESS_RESOURCES

	#define DURIN_POST_PROCESS_PARAMETERS(Field) \
		Field(FamilyReady, (std::optional<TRDGValueRead<FSceneColorPassResult>>), MakeRDGValueFieldMetadata) \
		Field(SceneColor, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(DeferredLighting, (std::optional<TRDGValueRead<FIsolatedDeferredPassResult>>), MakeRDGValueFieldMetadata) \
		Field(BasePassDebugCompletion, (std::optional<TRDGValueRead<FGBufferPassResult>>), MakeRDGValueFieldMetadata) \
		Field(Material, (FPostProcessMaterialOutput), MakeRDGNestedFieldMetadata) \
		Field(Completion, (TRDGValueWrite<FPostProcessPassResult>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FPostProcessPassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FPostProcessPassParameters, RENDERER_API, DURIN_POST_PROCESS_PARAMETERS);
	#undef DURIN_POST_PROCESS_PARAMETERS

	struct FPostProcessGraphOutput final
	{
		TRDGValueHandle<FPostProcessPassResult> Completion;
		FRDGTextureHandle Output;
	};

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
		bool bHasEditorAssistance;
		std::optional<TRDGValueHandle<FSceneColorPassResult>> FamilyReady;
		bool bPresentOutput;
		FPreparedPostProcess&& Draw;
	};

	inline constexpr std::string_view PostProcessPassName = "Scene.PostProcess";
	auto AddPostProcessPasses(FRDGBuilder& Graph, const FPostProcessFeatureInputs& Inputs)
		-> FPostProcessGraphOutput;
} // namespace Durin
