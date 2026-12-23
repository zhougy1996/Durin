#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassProcessor.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Misc/CoreTypes.h"
#include "RendererAPI.h"
#include "Renderers/MeshRenderPreparationCommon.h"

namespace Durin
{
	class FGPUSceneDynamicContext;
	class FInstanceCullingContext;
	class FScene;
	class FMaterial;
	namespace RendererPrivate { class FSurfaceMaterialResources; }
	class FRHICommandListImmediate;
	class FRHICommandList;
	struct FStaticMeshRenderObservations;
	struct FInstanceCullingDrawParams;
	struct FMeshDrawCommandPassSet;
	namespace RendererPrivate { class FCachedMeshDrawCommandStorage; struct FMeshPassShaderBindings; class FMeshPassProcessor; }
	enum class ERasterMode : uint8;
	enum class ERenderMode : uint8;
	struct FRHIUniformBufferRange;
	struct FSceneView;
	enum class EMeshBasePass : uint8;

	struct FSceneVisibilityResult;
	struct FHitProxyPassBindings
	{
		std::unordered_map<uint64, uint32> Ids;
		std::vector<uint32> DirectIds;
		std::vector<FRHIUniformBufferRange> IdUniforms;
		bool bFrameDependent = false;
	};

	// Selects scene commands and prepares frame-local draws for uncached passes.
	class FStaticMeshRenderer final
	{
	public:
		explicit FStaticMeshRenderer(RendererPrivate::FSurfaceMaterialResources& InSurfaceMaterials)
			: SurfaceMaterials(InSurfaceMaterials) {}
		// Pure recording over prepared immutable resources; counters belong to the caller.
		static auto RecordShadow(FRHICommandList& CommandList, FMeshDrawCommandPassSet& ResolvedView,
			const FInstanceCullingDrawParams& PassParameters) -> void;

		FStaticMeshRenderer(const FStaticMeshRenderer&) = delete;
		auto operator=(const FStaticMeshRenderer&)
			-> FStaticMeshRenderer& = delete;

		auto ExecutePass_RenderThread(FRHICommandListImmediate& CommandList, FMeshDrawCommandPassSet& ResolvedView,
			RendererPrivate::EMeshPipelinePass Pass, EMeshBasePass Bucket, const FSceneView& View, const FInstanceCullingDrawParams* PassParameters = nullptr) -> void;
		auto FinalizeExecution_RenderThread(FMeshDrawCommandPassSet& ResolvedView)
			-> void;
		auto BuildMeshPasses(FRHICommandListImmediate& Commands, FScene& Scene, const FSceneView& View,
			FSceneVisibilityResult& Selection, FGPUSceneDynamicContext& Dynamic, FMeshDrawCommandPassSet& Output,
			ERenderPreparationMode Mode, std::optional<std::array<float, 3>> Bias = {},
			FHitProxyPassBindings* Picking = nullptr) -> bool;

	private:
		RendererPrivate::FSurfaceMaterialResources& SurfaceMaterials;
	};
} // namespace Durin
