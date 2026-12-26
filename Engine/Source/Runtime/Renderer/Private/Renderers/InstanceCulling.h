#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingContext.h"
#include "Renderers/ViewPreparationMath.h"

namespace Durin
{
	// One lazy kernel pair shared by the graph's views and cascades.
	class FInstanceCullingResources
	{
	public:
		RENDERER_API FInstanceCullingResources();
		RENDERER_API ~FInstanceCullingResources();

	private:
		friend class FInstanceCullingManager;
		auto Prepare_RenderThread() -> bool;
		struct FState;
		std::unique_ptr<FState> State;
	};

	// Shared admission and deferred batches for one graph's view family.
	class FInstanceCullingManager
	{
	public:
		RENDERER_API FInstanceCullingManager(FRDGBuilder& InGraph, FSceneUniformBuffer& InSceneUniforms, FInstanceCullingResources& InResources);
		auto BeginDeferredCulling(bool bAllowAsyncCompute) -> void
		{
			DeferredContext = nullptr;
			bAsyncCompute = bAllowAsyncCompute;
		}

	private:
		friend class FInstanceCullingContext;
		friend struct FInstanceCullingContextTestAccess;
		auto PrepareResources(FInstanceCullingTelemetry& Stats) -> bool;
		auto AddBatch(FInstanceCullingContext& Context, FInstanceCullingDrawParams& Output,
			const Tasks::FTask& Setup, uint32 MaxInstances) -> void;
		auto DeclareBatch(FInstanceCullingMergedContext& Merged, RendererPrivate::EMeshPipelinePass Phase) -> void;
		FSceneUniformBuffer& SceneUniforms;
		FInstanceCullingMergedContext* DeferredContext = nullptr;
		bool bAsyncCompute = false;
		bool bSupportsIndirectDraw = false;
		FRDGBuilder& Graph;
		uint32 MaxStorageBytes = UINT32_MAX;
		std::array<uint32, 3> DispatchLimits{UINT32_MAX, UINT32_MAX, UINT32_MAX};
		uint32 MaxGroups = UINT32_MAX;
		FInstanceCullingResources& Resources;
	};
} // namespace Durin
