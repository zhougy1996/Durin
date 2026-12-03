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

	BEGIN_RDG_PARAMETERS(FGBufferPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FGBufferPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Colors, (std::array<FRDGColorAttachmentBinding, 5>), MakeRDGColorAttachmentBindingMetadata)
		RDG_PARAMETER_FIELD(Depth, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	// The first writer clears each attachment. Later writers preserve sibling rectangles.
	struct FGBufferViewBindings final
	{
		FGBufferTextureHandles Textures;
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

		auto BindView(size_t Index, EGBufferLayout Layout, const FGBufferTextureHandles& Textures) const -> FGBufferViewBindings
		{
			check(FirstColorWriter && Index >= *FirstColorWriter);
			const bool bUsesModelData = Layout == EGBufferLayout::WithModelData;
			check(!bUsesModelData || (Textures.ModelData && FirstModelDataWriter && Index >= *FirstModelDataWriter));
			return {
				{Textures.Colors, bUsesModelData ? Textures.ModelData : FRDGTextureHandle{}},
				Index != *FirstColorWriter,
				bUsesModelData && Index != *FirstModelDataWriter};
		}

	private:
		std::optional<size_t> FirstColorWriter;
		std::optional<size_t> FirstModelDataWriter;
	};

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent, EGBufferLayout Layout) -> FGBufferTextureHandles;

	struct FGBufferGraphOutput final
	{
		TRDGValueHandle<FGBufferPassResult> Completion;
		std::optional<FGBufferTextureHandles> Textures;
		FRDGTextureHandle Depth;
		FRDGTextureHandle BasePassColor;
		FRDGTextureHandle BasePassDebug;
		TRDGValueHandle<FGBufferPassResult> BasePassDebugCompletion;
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
		bool bIsolatedDeferred;
	};

	inline constexpr std::string_view GBufferPassName = "Scene.GBuffer";
	auto AddGBufferPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FGBufferFeatureInputs& Inputs)
		-> FGBufferGraphOutput;
} // namespace Durin
