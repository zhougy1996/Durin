#pragma once

#include "CoreMinimal.h"
#include "Engine/WorldSubsystem.h"
#include "WaterAPI.h"
#include "WaterBodyComponent.h"
#include "WaterSubsystem.gen.h"

namespace Durin
{
	class DWaterZoneComponent;
	class FWaterSceneData;

	DCLASS()
	class DWaterSubsystem final : public DTickableWorldSubsystem
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DWaterSubsystem(const FObjectInitializer& Initializer);
		WATER_API auto GetWaterTimeSeconds() const -> double;
		WATER_API auto QueryWater(FVector3 WorldPoint, std::optional<double> Seconds = {}) const -> std::optional<FWaterBodySample>;
		WATER_API auto Deinitialize() noexcept -> void override;
		WATER_API auto Tick(float DeltaSeconds) noexcept -> void override;
		auto IsTickableInEditor() const -> bool override { return true; }
		WATER_API auto OnRenderSceneChanged(FSceneInterface*, FSceneInterface*) noexcept -> void override;
	private:
		friend class DWaterBodyComponent;
		friend class DWaterZoneComponent;
		auto GetSortedBodies() const -> std::vector<const DWaterBodyComponent*>;
		auto RegisterBody(DWaterBodyComponent& Body) -> void;
		auto UnregisterBody(DWaterBodyComponent& Body) -> void;
		auto InvalidateZones() -> void;
		auto RegisterZone(DWaterZoneComponent& Zone) -> bool;
		auto UnregisterZone(DWaterZoneComponent& Zone) -> void;
		auto PublishWaterData(std::vector<FVector4f> Data) -> void;
		auto ReleaseWaterData() -> void;
		std::shared_ptr<FWaterSceneData> WaterData;
		std::vector<TWeakObjectPtr<DWaterBodyComponent>> Bodies;
		TWeakObjectPtr<DWaterZoneComponent> Zone;
	};
}
