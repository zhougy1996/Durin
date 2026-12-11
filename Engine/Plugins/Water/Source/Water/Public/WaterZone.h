#pragma once

#include "CoreMinimal.h"
#include "Components/MeshComponent.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Actor.h"
#include "WaterAPI.h"
#include "WaterWaveTypes.h"
#include "WaterZone.gen.h"

namespace Durin
{
	class DWaterSubsystem;
	class DMaterialInterface;
	struct FStaticMeshRenderData;
	struct FWaterTileData;

	DSTRUCT(ScriptType)
	struct FWaterZoneSettings
	{
		GENERATED_BODY()
		DPROPERTY(Edit, ScriptReadWrite)
		uint32 TilesPerAxis = 4;
		DPROPERTY(Edit, ScriptReadWrite)
		double TileSize = 16;
		DPROPERTY(Edit, ScriptReadWrite)
		uint32 CellsPerTile = 16;
	};

	using FWaterWaveLanes = std::array<float, PrimitiveWaterWaves * WaterWaveDataStride>;

	DCLASS()
	class DWaterZoneTileComponent final : public DMeshComponent
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DWaterZoneTileComponent(const FObjectInitializer& Initializer);
		WATER_API auto CreateSceneProxy() -> std::unique_ptr<FPrimitiveSceneProxy> override;
	private:
		friend class DWaterZoneComponent;
		auto SetTile(FWaterTileData Data, DMaterialInterface* InMaterial) -> void;
		std::shared_ptr<FStaticMeshRenderData> Geometry;
		FWaterWaveLanes InstanceWaves{};
		DPROPERTY(Transient)
		TObjectPtr<DMaterialInterface> WaterMaterial;
	};

	DCLASS(DisplayName = "Water Zone")
	class DWaterZoneComponent final : public DSceneComponent
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DWaterZoneComponent(const FObjectInitializer& Initializer);
		WATER_API auto SetSettings(const FWaterZoneSettings& Value) -> bool;
		auto GetDiagnostic() const -> const std::string& { return Diagnostic; }
		auto GetTileSectionCount() const -> uint32 { return uint32(Tiles.size()); }
		auto GetTriangleCounts() const -> std::array<uint32, 2> { return TriangleCounts; }
		WATER_API auto OnRegister() -> void override;
		WATER_API auto OnUnregister() -> void override;
		WATER_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
	protected:
		WATER_API auto OnUpdateTransform() -> void override;
	private:
		friend class DWaterSubsystem;
		auto Refresh() -> void;
		auto Invalidate() -> void { bDirty = true; }
		auto ClearTiles() -> void;
		DPROPERTY(Edit)
		FWaterZoneSettings Settings;
		DPROPERTY(Edit, AlwaysSerialize)
		TSoftObjectPtr<DMaterialInterface> WaterMaterial;
		TWeakObjectPtr<DWaterSubsystem> RegisteredSubsystem;
		std::vector<TStrongObjectPtr<DWaterZoneTileComponent>> Tiles;
		std::array<uint32, 2> TriangleCounts{};
		std::string Diagnostic;
		bool bDirty = true;
	};

	DCLASS(DisplayName = "Water Zone")
	class AWaterZoneActor final : public AActor
	{
		GENERATED_BODY()
	public:
		WATER_API explicit AWaterZoneActor(const FObjectInitializer& Initializer);
		auto GetZone() const -> DWaterZoneComponent* { return Zone.Get(); }
	private:
		DPROPERTY()
		TObjectPtr<DWaterZoneComponent> Zone;
	};
}
