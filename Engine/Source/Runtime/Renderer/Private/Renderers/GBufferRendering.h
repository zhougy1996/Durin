#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshDrawCommandStats.h"

#include "Renderers/SceneRendererProfiling.h"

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

	BEGIN_RDG_PARAMETERS(FGBufferPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	// The first writer clears each attachment. Later writers preserve sibling rectangles.
	struct FGBufferViewBindings final
	{
		FGBufferTextures Textures;
		bool bLoadColors;
		bool bLoadModelData;
	};

	// Collect GBuffer writers in view order before creating the shared attachments.
	class FGBufferFamilyLayout final
	{
	public:
		void AddView(size_t Index, EGBufferLayout Layout)
		{
			if (!FirstColorWriter) FirstColorWriter = Index;
			if (Layout == EGBufferLayout::WithModelData && !FirstModelDataWriter) FirstModelDataWriter = Index;
		}

		auto GetLayout() const -> std::optional<EGBufferLayout>
		{
			if (FirstModelDataWriter) return EGBufferLayout::WithModelData;
			if (FirstColorWriter) return EGBufferLayout::Default;
			return std::nullopt;
		}

		auto BindView(size_t Index, EGBufferLayout Layout, const FGBufferTextures& Textures) const -> FGBufferViewBindings
		{
			check(FirstColorWriter && Index >= *FirstColorWriter);
			const bool bUsesModelData = Layout == EGBufferLayout::WithModelData;
			check(!bUsesModelData || (Textures.ModelData && FirstModelDataWriter && Index >= *FirstModelDataWriter));
			return {
				{Textures.Colors, bUsesModelData ? Textures.ModelData : FRDGTextureRef{}},
				Index != *FirstColorWriter,
				bUsesModelData && Index != *FirstModelDataWriter};
		}

	private:
		std::optional<size_t> FirstColorWriter;
		std::optional<size_t> FirstModelDataWriter;
	};

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent, EGBufferLayout Layout) -> FGBufferTextures;

	struct FGBufferGraphOutput final
	{
		bool bHasDrawCommands = false;
		std::optional<FGBufferTextures> Textures;
		FRDGTextureRef Depth = nullptr;
		FRDGTextureRef BasePassColor = nullptr;
		FRDGTextureRef BasePassDebug = nullptr;
	};

	auto QueueGBufferInstanceCulling(FInstanceCullingManager& CullingManager, const FPreparedReceiverGeometry& Receiver,
		FResolvedSceneResources& Resolved, FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute,
		bool bObserveVisibility, EGPUCullingFailure Failure) -> void;

	struct FGBufferFeatureInputs final
	{
		const FSceneView& View;
		const FPreparedReceiverGeometry& Receiver;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FStaticMeshRenderer& StaticMeshes;
		RendererPrivate::FMeshDrawCommandStatsManager& MeshDrawCommandStats;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		const std::optional<FGBufferViewBindings>& GBuffer;
		FGBufferDebugRenderer& DebugRenderer;
		const FSceneViewRenderOptions& Options;
		bool bFailDebugUniform = false;
		bool bIsolatedDeferred;
	};

	inline constexpr std::string_view GBufferPassName = "Scene.GBuffer";
	auto AddGBufferPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FGBufferFeatureInputs& Inputs)
		-> FGBufferGraphOutput;
} // namespace Durin
