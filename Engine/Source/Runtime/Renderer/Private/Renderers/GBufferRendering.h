#pragma once

#include "CoreMinimal.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshDrawCommandStats.h"

#include "Renderers/SceneRenderGraphTypes.h"
#include "Renderers/MeshRendererShared.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FViewInfo;
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FPreparedReceiverGeometry;
	struct FSceneRenderTelemetry;

	BEGIN_RDG_PARAMETERS(FGBufferPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	// The first writer clears each attachment. Later writers preserve sibling rectangles.
	struct FGBufferViewBindings final
	{
		FGBufferTextures Textures;
		bool bLoadColors;
	};

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FGBufferTextures;

	struct FGBufferFeatureInputs final
	{
		const FViewInfo& View;
		const FPreparedReceiverGeometry& Receiver;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		RendererPrivate::FMeshDrawCommandStatsManager& MeshDrawCommandStats;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		const std::optional<FGBufferViewBindings>& GBuffer;
		FFullscreenGeometryResources& FullscreenGeometry;
		const FSceneViewRenderOptions& Options;
		bool bIsolatedDeferred;
	};

	inline constexpr std::string_view GBufferPassName = "Scene.GBuffer";
	auto AddGBufferPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FGBufferFeatureInputs& Inputs)
		-> FGBufferGraphOutput;
} // namespace Durin
