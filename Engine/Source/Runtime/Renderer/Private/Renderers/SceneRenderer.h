#pragma once

#include "CoreMinimal.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/SceneRenderGraphTypes.h"
#include "Resources/EnvironmentLightingResources.h"

#include "Renderers/ViewInfo.h"
#include "Renderers/SceneVisibility.h"
#include "IRendererModule.h"
#include "RDG/RDGDefinitions.h"
#include "RDG/RDGParameters.h"
#include "Tasks/Task.h"

namespace Durin
{
	class FInstanceCullingManager;
	struct FPreparedPostProcess;
	class FScene;
	struct FRendererResources;
	struct FDeferredDirectionalLightingPassResources;

	// One submission owns all prepared views and their shared graph textures.
	class FSceneRenderer final
	{
	public:
		FSceneRenderer(FRendererResources& SharedResources, const FSceneViewFamily& Family, FRHITexture& Output);
		~FSceneRenderer();
		FSceneRenderer(const FSceneRenderer&) = delete;
		auto operator=(const FSceneRenderer&) -> FSceneRenderer& = delete;
		FSceneRenderer(FSceneRenderer&&) = delete;
		auto operator=(FSceneRenderer&&) -> FSceneRenderer& = delete;
		auto ExecuteFamily(FRHICommandListImmediate& Commands) -> FSceneViewFamilyResult;
	private:
		auto Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FInstanceCullingManager& InstanceCullingManager) -> bool;
		static auto CreateSceneTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FSceneTextures;
		auto AddBasePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			size_t ViewIndex) -> void;
		auto AddLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
			const FSortedLightSetSceneInfo& SortedLightSet) -> bool;
		auto AddOutputPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View, uint32 ViewIndex,
			FPreparedPostProcess&& Draw) -> void;
		bool SetupSharedBasePassParameters(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const FViewInfo& View, FDeferredDirectionalLightingPassResources& Lighting,
			TRDGUniformBufferRef<FBasePassUniformParameters>& BasePass);
		auto PrepareViewLighting(FRHICommandListImmediate& Commands, FViewInfo& View) -> void;

		auto LaunchVisibilityAndPrepareLights(FVisibilityTaskData& Visibility) -> bool;
		auto AddLightGridPass(FRDGBuilder& Graph, FViewInfo& View, const FSortedLightSetSceneInfo& SortedLightSet) -> bool;
		auto InitFamilyLayout() -> ERenderViewResult;
		struct FInitViewTasks;
		auto BeginInitViews(FRHICommandListImmediate& Commands,
			FInitViewTasks& InitTasks) -> ERenderViewResult;
		auto EndInitViews(FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
			FInitViewTasks& InitTasks) -> ERenderViewResult;
		auto BuildFamilyGraph(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result) -> bool;
		auto SetupMeshDrawCommands(FRDGBuilder& Graph, FViewInfo& ViewInfo, FInstanceCullingManager& Manager) -> void;
		void WaitForMeshPassSetup() const;
		auto FinishViews(FSceneViewFamilyResult& Result) -> void;
		auto LaunchShadowGather(FViewInfo& ViewInfo, const Tasks::FTask& Publication) -> Tasks::TTask<bool>;

		FRendererResources& SharedResources;
		const FSceneViewFamily& Family;
		FRHITexture& Output;
		FScene* const Scene;
		const FFamilyPipelineState FamilyPipelineState;
		FGPUSceneDynamicContext GPUSceneDynamicContext;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniforms;
		// Sized before preparation. Pass callbacks retain references to these records.
		std::vector<FViewInfo> Views;
		FSortedLightSetSceneInfo SortedLights;
		std::shared_ptr<const FSkyLightingGeneration> SkyLighting;
		std::shared_ptr<const FReflectionCaptureList> Reflections;
		FSceneTextures SceneTextures;
		FRDGTextureRef OutputTexture = nullptr;
	};
} // namespace Durin
