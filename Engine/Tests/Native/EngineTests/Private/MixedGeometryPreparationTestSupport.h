#pragma once

#include "CoreMinimal.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "SceneTestAccess.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/SplineMeshSceneProxy.h"

namespace Durin::Tests::Preparation
{
	inline auto MakeMixedGeometryMaterials() -> std::vector<FMaterialRenderProxy*>
	{
		return {
			MakeMaterial(EMaterialBlendMode::Opaque),
			MakeMaterial(EMaterialBlendMode::Masked),
			MakeMaterial(EMaterialBlendMode::Translucent),
			MakeMaterial(EMaterialBlendMode::Opaque, true)};
	}

	inline auto AddMixedGeometry(FScene& Scene, FStaticMeshRenderData& RenderData,
		const std::vector<FMaterialRenderProxy*>& Materials, size_t PrimitiveCount) -> void
	{
		EnqueueRenderCommand("InitializePreparedStaticMeshResources",
			[&](FRHICommandListImmediate& CommandList) {
				ASSERT_TRUE(RenderData.InitResources(CommandList));
			});
		FlushRenderingCommands();

		for (size_t Index = 0; Index < PrimitiveCount; ++Index)
		{
			std::unique_ptr<FPrimitiveSceneProxy> Proxy;
			if (Index % 2 == 0)
			{
				Proxy = std::make_unique<FStaticMeshSceneProxy>(
					&RenderData, Materials);
			}
			else
			{
				FSplineMeshRenderDynamicData Dynamic{
					.Params = {},
					.LocalBounds = FBox({-2.0, -2.0, -1.0}, {120.0, 40.0, 20.0})};
				Dynamic.Params.EndPosition = {100.0, 30.0, 10.0};
				Dynamic.Params.EndTangent = {80.0, 0.0, 10.0};
				Dynamic.Params.SourceForwardMin = -1.0;
				Dynamic.Params.SourceForwardMax = 1.0;
				Proxy = std::make_unique<FSplineMeshSceneProxy>(
					&RenderData, Materials, Dynamic);
			}
			FSceneInterfaceTestAccess::AddPrimitiveProxy(
				Scene, FPrimitiveComponentId(1000 + Index), std::move(Proxy),
				FMatrix(1.0));
		}
	}
}
