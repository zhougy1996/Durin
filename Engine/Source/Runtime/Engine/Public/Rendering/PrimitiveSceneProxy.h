#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "RHIFeatureLevel.h"
#include "Math/Box.h"
#include "StaticMesh/StaticMeshLODSelection.h"
#include "Rendering/PrimitiveCustomData.h"
#include "PrimitiveSceneShaderData.h"
#include "Rendering/PrimitiveRenderParticipation.h"

namespace Durin
{
	struct FSceneView;
	class FRHICommandListBase;
	class FMaterialRenderBinding;
	struct FMeshCollectionContext;
	class FStaticPrimitiveDrawInterface;
	class FInstanceSceneDataBuffers;
	class FMeshBatchCollector;
	// Stores renderer-owned state detached from the game-thread primitive component.
	enum class EPrimitiveSceneProxyKind : uint8
	{
		StaticMesh,
		SplineMesh,
		Generic
	};

	// Defines the common render-thread interface for all primitive proxy types.
	class FPrimitiveSceneProxy
	{
	public:
		auto GetLocalToWorld() const -> const FMatrix& { return LocalToWorld; }
		auto GetWinding() const -> int8 { return Winding; }
		auto GetFeatureLevel() const -> ERHIFeatureLevel { return FeatureLevel; }
		auto SetFeatureLevel(ERHIFeatureLevel Value) -> void { FeatureLevel = Value; }
		auto GetRenderParticipation() const -> const FPrimitiveRenderParticipation& { return RenderParticipation; }
		auto SetRenderParticipation(FPrimitiveRenderParticipation Value) -> void { RenderParticipation = Value; }
		ENGINE_API virtual ~FPrimitiveSceneProxy() = default;
		virtual void CreateRenderThreadResources(FRHICommandListBase&) {}
		virtual void DestroyRenderThreadResources() {}
		auto GetCustomPrimitiveData() const -> const FPrimitiveCustomData& { return CustomPrimitiveData; }
		virtual auto GetUsedMaterials() const -> std::span<FMaterialRenderBinding* const> { return {}; }
		virtual auto GetKind() const -> EPrimitiveSceneProxyKind { return EPrimitiveSceneProxyKind::Generic; }
		virtual auto GetLocalBounds() const -> FBox = 0;
		virtual auto CanBeOccluded() const -> bool { return false; }
		// Instance payload for a primitive using the ordinary single-instance draw path.
		virtual auto GetDefaultInstanceCustomData() const -> FPrimitiveCustomData { return {}; }
		// Null describes the ordinary single instance; an empty snapshot draws none.
		// Borrow during synchronous collection only. Null selects one implicit instance.
		virtual auto GetInstanceSceneDataBuffers() const -> const FInstanceSceneDataBuffers* { return nullptr; }
		// Optional value snapshot for threshold-based LOD preparation. Capture and
		// collection belong to one render command, without intervening scene mutation.
		virtual auto CaptureLODSelection_RenderThread() const -> std::optional<FMeshLODSelectionSnapshot> { return {}; }
		// Called concurrently for different views. Read only immutable proxy and view facts.
		virtual auto GetViewRelevance(const FSceneView&) const -> FPrimitiveViewRelevance
		{
			return {.bDrawRelevance = RenderParticipation.bRenderInMainPass, .bDynamicRelevance = true,
				.bRenderInMainPass = RenderParticipation.bRenderInMainPass, .bShadowRelevance = RenderParticipation.bCastShadow};
		}
		virtual auto DrawStaticElements(FStaticPrimitiveDrawInterface*) const -> void {}
		// Called on the rendering thread; an empty default emits no geometry.
		virtual auto CollectMeshBatches(
			const FMeshCollectionContext&, FMeshBatchCollector&) const -> void {}
	private:
		friend class FScene;
		friend class FPrimitiveSceneInfo;
		auto SetTransform(const FMatrix& InLocalToWorld) -> void
		{
			LocalToWorld = InLocalToWorld;
			Winding = GetMeshWinding(LocalToWorld);
			OnTransformChanged();
		}
		virtual auto OnTransformChanged() -> void {}
		FMatrix LocalToWorld{1.0};
		int8 Winding = 1;
		bool bForceHidden = false;
		FPrimitiveCustomData CustomPrimitiveData;
		FPrimitiveRenderParticipation RenderParticipation;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
	};
}
