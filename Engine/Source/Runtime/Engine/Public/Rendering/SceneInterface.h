#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "RHIFeatureLevel.h"
#include "Misc/Guid.h"
#include "Rendering/PrimitiveComponentId.h"
#include "Rendering/InstanceSceneDataBuffers.h"
#include "Rendering/PrimitiveCustomData.h"

namespace Durin
{
	enum class EMaterialQualityLevel : uint8;
	class FMaterialRenderProxy;
	class FWaterSceneData;
	class DWorld;
	class DLightComponent;
	class DInstancedStaticMeshComponent;
	class IRendererModule;
	class DPrimitiveComponent;
	class DSkyLightComponent;
	class DVolumetricCloudComponent;
	struct FMaterialRenderProxyBindingUpdate;
	struct FMaterialParameterCollectionSnapshot;
	struct FSplineMeshRenderDynamicData;
	struct FStaticMeshRenderData;

	// Defines the game-thread publication boundary of a renderer-owned scene.
	class FSceneInterface
	{
	public:
		ENGINE_API FSceneInterface();
		ENGINE_API explicit FSceneInterface(ERHIFeatureLevel InFeatureLevel);
		// Game thread only. Standalone and retiring scenes have no World.
		auto GetWorld() const -> DWorld* { return OwningWorld; }
		auto GetFeatureLevel() const -> ERHIFeatureLevel { return FeatureLevel; }
		// Set by preview scenes before registering primitives.
		auto SetMaterialQualityOverride(std::optional<EMaterialQualityLevel> Quality) -> void { MaterialQualityOverride = Quality; }
		ENGINE_API auto GetMaterialQuality() const -> EMaterialQualityLevel;
		ENGINE_API static auto GetDefaultFeatureLevel() -> ERHIFeatureLevel;
		ENGINE_API virtual ~FSceneInterface() = default;
		virtual auto GetRendererModule() const -> IRendererModule* { return nullptr; }

		virtual auto AddPrimitive(DPrimitiveComponent* Primitive) -> void = 0;
		virtual auto RemovePrimitive(DPrimitiveComponent* Primitive) -> void = 0;
		virtual auto AddLight(DLightComponent* Light) -> void = 0;
		virtual auto RemoveLight(DLightComponent* Light) -> void = 0;
		virtual auto AddSkyLight(DSkyLightComponent* SkyLight) -> void = 0;
		virtual auto RemoveSkyLight(DSkyLightComponent* SkyLight) -> void = 0;
		virtual auto AddVolumetricCloud(
			DVolumetricCloudComponent* Cloud
		) -> void = 0;
		virtual auto RemoveVolumetricCloud(
			DVolumetricCloudComponent* Cloud
		) -> void = 0;

		virtual auto UpdateSkyLighting() -> void = 0;
		// Render-thread structural material update; parameter values stay in stable Uniforms.
		virtual auto UpdateStaticDrawListsForMaterials(std::span<FMaterialRenderProxy* const>) -> void {}
		virtual auto InvalidateOcclusionHistory_RenderThread() -> void {}
		virtual auto OnStaticMeshGeometryChanged_RenderThread(const FStaticMeshRenderData&) -> void { InvalidateOcclusionHistory_RenderThread(); }

		virtual auto Release() -> void = 0;

		virtual auto UpdatePrimitiveTransform(
			FPrimitiveComponentId PrimitiveId,
			const FMatrix& Transform
		) -> void = 0;
		virtual auto UpdatePrimitiveVisibility(
			FPrimitiveComponentId PrimitiveId,
			bool bVisible
		) -> void = 0;

		virtual auto UpdatePrimitiveMaterialBinding(
			FPrimitiveComponentId PrimitiveId,
			const FMaterialRenderProxyBindingUpdate& Update
		) -> void = 0;
		virtual auto UpdateMaterialParameterCollection(
			std::shared_ptr<const FMaterialParameterCollectionSnapshot> Snapshot) -> void = 0;
		virtual auto UpdatePrimitiveCustomData(FPrimitiveComponentId Id, FPrimitiveCustomData Data) -> void = 0;
		// Game thread. Publish before queuing readers. FlushRenderingCommands only waits for submitted work.
		ENGINE_API auto SendAllEndOfFrameUpdates() -> void;
		virtual auto UpdatePrimitiveInstances(FPrimitiveComponentId Id, FInstanceUpdateChangeSet Changes) -> void = 0;
		virtual auto RemoveMaterialParameterCollection(FGuid CollectionId) -> void = 0;
		// Immediate GameThread snapshot, ordered with proxy add/remove; not replayable async work.
		virtual auto UpdateSplineMeshDynamicData(
			FPrimitiveComponentId PrimitiveId,
			FSplineMeshRenderDynamicData DynamicData
		) -> void = 0;
		auto SetWaterData_RenderThread(const std::shared_ptr<FWaterSceneData>& Data) -> void { WaterData = Data; }
		auto GetWaterData_RenderThread() const -> std::shared_ptr<const FWaterSceneData> { return WaterData.lock(); }
	private:
		friend class DWorld;
		DWorld* OwningWorld = nullptr;
		friend class DInstancedStaticMeshComponent;
		// Registration owns membership. Components cancel before detaching from this scene.
		std::unordered_set<DInstancedStaticMeshComponent*> PendingInstanceUpdates;
		std::weak_ptr<const FWaterSceneData> WaterData;
		const ERHIFeatureLevel FeatureLevel;
		std::optional<EMaterialQualityLevel> MaterialQualityOverride;
	};
} // namespace Durin
