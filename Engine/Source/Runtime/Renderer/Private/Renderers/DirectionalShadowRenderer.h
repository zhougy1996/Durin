#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FRendererResourceCoordinator;
	class FRHICommandListImmediate;
	struct FViewInfo;
	class FStaticMeshRenderer;
	class FGPUSceneDynamicContext;
	class FStaticMeshSectionResourceContext;
	class FScene;
	struct FPreparedDirectionalShadow;
	struct FResolvedDirectionalShadow;
	struct FViewRenderTelemetry;

	// Each active shadow light needs a distinct depth array until lighting has consumed it.
	class FDirectionalShadowRenderer final
	{
	public:
		explicit FDirectionalShadowRenderer(
			FRendererResourceCoordinator& InCoordinator);
		~FDirectionalShadowRenderer();

		// Returns whether all requested caster resources are complete. The resolved target permits drawing ready casters.
		auto PrepareResources_RenderThread(FRHICommandListImmediate& CommandList, FScene* Scene,
			FStaticMeshRenderer& StaticMeshes, size_t LightIndex, const FPreparedDirectionalShadow& Shadow,
			FResolvedDirectionalShadow& ResolvedShadow, FViewRenderTelemetry& Telemetry,
			FStaticMeshSectionResourceContext& ResourceContext, const FGPUSceneDynamicContext& ExpectedContext) -> void;
		auto Trim_RenderThread(std::span<const FViewInfo> Views) -> void;
		auto ReleaseResources_RenderThread() -> void;

	private:
		struct FSlot;
		FRendererResourceCoordinator& Coordinator;
		std::vector<FSlot> Slots;
	};
}
