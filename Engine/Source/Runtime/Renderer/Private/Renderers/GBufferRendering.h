#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshDrawCommandStats.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/SceneRenderGraphTypes.h"
#include "Renderers/GBufferRenderer.h"
#include "Renderers/MeshRendererShared.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FGBufferRenderer;
	class FGBufferDebugRenderer;
	class FRHICommandListImmediate;
	class FStaticMeshRenderer;
	struct FPreparedReceiverGeometry;
	struct FSceneRenderTelemetry;
	struct FSceneView;

	#define DURIN_GBUFFER_PASS_FIELDS(Field) \
		Field(Completion, (TRDGValueWrite<FGBufferPassResult>), MakeRDGValueFieldMetadata) \
		Field(Colors, (std::array<std::optional<FRDGColorAttachmentBinding>, 5>), MakeRDGColorAttachmentBindingMetadata) \
		Field(Depth, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata) \
		Field(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FGBufferPassParameters, RENDERER_API, DURIN_GBUFFER_PASS_FIELDS);
	#undef DURIN_GBUFFER_PASS_FIELDS

	// The first writer clears each attachment. Later writers preserve sibling rectangles.
	struct FGBufferViewBindings final
	{
		FGBufferTextureHandles Textures;
		bool bLoadColors;
		bool bLoadModelData;
	};

	auto AcquireGBufferTextures(FRDGBuilder& Graph, FSceneTextures& SceneTextures, EGBufferLayout Layout) -> FGBufferViewBindings;

	struct FGBufferGraphOutput final
	{
		std::optional<TRDGValueHandle<FGBufferPassResult>> Completion;
		std::optional<FGBufferTextureHandles> Textures;
		FRDGTextureHandle Depth;
		FRDGTextureHandle BasePassColor;
		std::optional<FRDGTextureHandle> BasePassDebug;
		std::optional<TRDGValueHandle<FGBufferPassResult>> BasePassDebugCompletion;
	};

	struct FGBufferFeatureInputs final
	{
		const FSceneView& View;
		const FPreparedReceiverGeometry& Receiver;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FInstanceCullingManager& CullingManager;
		FStaticMeshRenderer& StaticMeshes;
		RendererPrivate::FMeshDrawCommandStatsManager& MeshDrawCommandStats;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		const std::optional<FGBufferViewBindings>& GBuffer;
		FGBufferDebugRenderer& DebugRenderer;
		const FSceneViewRenderOptions& Options;
		EGPUCullingFailure Failure = EGPUCullingFailure::None;
		const FSceneFrameFeaturePlan::FGBuffer& Feature;
		bool bIsolatedDeferred;
	};

	inline constexpr std::string_view GBufferPassName = "Scene.GBuffer";
	auto AddGBufferPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FGBufferFeatureInputs& Inputs)
		-> FGBufferGraphOutput;
} // namespace Durin
