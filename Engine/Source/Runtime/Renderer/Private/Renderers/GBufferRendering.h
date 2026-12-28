#pragma once

#include "CoreMinimal.h"
#include "GBufferGraphOutput.h"
#include "RendererAPI.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	namespace RendererPrivate { class FMeshDrawCommandStatsManager; }
	struct FMeshDrawCommandPassSet;
	struct FSceneView;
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
		const FSceneView& View;
		FViewUniformBufferRef ViewUniform;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniform;
		FMeshDrawCommandPassSet& MeshPasses;
		FSceneRenderTelemetry& Telemetry;
		RendererPrivate::FMeshDrawCommandStatsManager& MeshDrawCommandStats;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		const std::optional<FGBufferViewBindings>& GBuffer;
	};

	inline constexpr std::string_view GBufferPassName = "Scene.GBuffer";
	auto AddGBufferPasses(FRDGBuilder& Graph, const FGBufferFeatureInputs& Inputs)
		-> FGBufferGraphOutput;
} // namespace Durin
