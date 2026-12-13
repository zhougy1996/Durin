#include "WaterZone.h"

#include "Asset/Load.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Logging/LogMacros.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "RenderingThread.h"
#include "WaterSubsystem.h"
#include "WaterSurfaceData.h"
#include "WaterZoneMesh.h"

namespace Durin
{
	namespace
	{
		auto GetDefaultWaterZoneMaterialPath() -> FSoftObjectPath
		{
			FSoftObjectPath Path;
			verify(FSoftObjectPath::TryCreateSerializedReference("/Plugins/Water/Materials/WaterZoneSurface.WaterZoneSurface", Path));
			return Path;
		}

		class FWaterTileSceneProxy final : public FStaticMeshSceneProxy
		{
		public:
			FWaterTileSceneProxy(std::shared_ptr<FStaticMeshRenderData> Data, FMaterialRenderProxyRef Material)
				: FStaticMeshSceneProxy(Data.get(), std::vector{std::move(Material)}), Owner(std::move(Data)) {}
		private:
			std::shared_ptr<FStaticMeshRenderData> Owner;
		};
	}

	AWaterZoneActor::AWaterZoneActor(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		Zone = CreateDefaultComponent<DWaterZoneComponent>("WaterZone");
		SetRootComponent(Zone);
	}

	DWaterZoneTileComponent::DWaterZoneTileComponent(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		SetCollisionEnabled(ECollisionEnabled::NoCollision);
		SetCastShadow(false);
	}

	auto DWaterZoneTileComponent::SetTile(FWaterTileData Data, DMaterialInterface* InMaterial) -> void
	{
		WaterMaterial = InMaterial;
		verify(SetCustomPrimitiveData(WaterSurfaceData::WaterBodyIndex, std::array{float(Data.WaterBodyIndex)}));
		SetWorldLocation(Data.Origin);
		Geometry = std::shared_ptr<FStaticMeshRenderData>(Data.Geometry.release(), [](FStaticMeshRenderData* Mesh) {
			EnqueueRenderCommand("ReleaseWaterTile", [Owner = std::shared_ptr<FStaticMeshRenderData>(Mesh)](FRHICommandListImmediate&) {
				Owner->ReleaseResources();
			});
		});
		EnqueueRenderCommand("InitializeWaterTile", [Owner = Geometry](FRHICommandListImmediate& Commands) {
			if (!Owner->InitResources(Commands)) DURIN_ERROR("Water tile resource initialization failed.");
		});
	}

	auto DWaterZoneTileComponent::GetUsedMaterials(std::vector<DMaterialInterface*>& OutMaterials) const -> void
	{
		if (WaterMaterial) OutMaterials.push_back(WaterMaterial.Get());
	}

	auto DWaterZoneTileComponent::CreateSceneProxy() -> std::unique_ptr<FPrimitiveSceneProxy>
	{
		if (!Geometry || !WaterMaterial || !GetRenderScene()) return {};
		auto Material = WaterMaterial->GetRenderProxy(GetRenderScene()->GetFeatureLevel());
		return Material ? std::make_unique<FWaterTileSceneProxy>(Geometry, std::move(Material)) : nullptr;
	}

	DWaterZoneComponent::DWaterZoneComponent(const FObjectInitializer& Initializer)
		: Super(Initializer), WaterMaterial(GetDefaultWaterZoneMaterialPath()) {}

	auto DWaterZoneComponent::SetSettings(const FWaterZoneSettings& Value) -> bool
	{
		if (!ValidateWaterZoneSettings(Value)) return false;
		Settings = Value;
		MarkPackageDirty();
		Invalidate();
		return true;
	}

	auto DWaterZoneComponent::OnRegister() -> void
	{
		Super::OnRegister();
		const auto* Owner = GetOwner();
		const auto* Level = Owner ? Owner->GetLevel() : nullptr;
		const auto* World = Level ? Level->GetWorld() : nullptr;
		RegisteredSubsystem = World ? World->GetSubsystem<DWaterSubsystem>() : nullptr;
		if (auto* Water = RegisteredSubsystem.Get(); Water && !Water->RegisterZone(*this))
			Diagnostic = "Only one Water Zone can render in this World.";
		Invalidate();
	}

	auto DWaterZoneComponent::OnUnregister() -> void
	{
		ClearTiles();
		if (auto* Water = RegisteredSubsystem.Get()) Water->UnregisterZone(*this);
		RegisteredSubsystem = nullptr;
		Super::OnUnregister();
	}

	auto DWaterZoneComponent::OnUpdateTransform() -> void
	{
		Super::OnUpdateTransform();
		Invalidate();
	}

	auto DWaterZoneComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		Invalidate();
	}

	auto DWaterZoneComponent::ClearTiles() -> void
	{
		for (auto& Tile : Tiles)
		{
			if (auto* Component = Tile.Get())
			{
				Component->UnregisterComponent();
				Component->Geometry.reset();
				Component->DestroyComponent();
			}
		}
		Tiles.clear();
		TriangleCounts = {};
	}

	auto DWaterZoneComponent::Refresh() -> void
	{
		auto* Water = RegisteredSubsystem.Get();
		if (!bDirty || !Water || Water->Zone.Get() != this || !Water->GetWorld()->GetRenderScene()) return;
		bDirty = false;
		ClearTiles();
		Water->ReleaseWaterData();
		Diagnostic.clear();
		const auto Bodies = Water->GetSortedBodies();
		auto Result = BuildWaterZoneMesh(Settings, FVector2(GetWorldTransform().Translation), Bodies);
		if (!Result) { Diagnostic = Result.error(); return; }
		if (Result->Tiles.empty()) return;
		auto* Material = WaterMaterial.IsNull() ? LoadObject<DMaterialInterface>(GetDefaultWaterZoneMaterialPath())
			: WaterMaterial.LoadSynchronous();
		if (!Material || Material->GetStaticProperties().ShadingModel != EMaterialShadingModel::SingleLayerWater)
		{
			Diagnostic = "Water Zone requires a Single Layer Water material.";
			return;
		}
		Water->PublishWaterData(std::move(Result->WaterData));
		Tiles.reserve(Result->Tiles.size());
		for (auto& Data : Result->Tiles)
		{
			for (uint32 LOD = 0; LOD < TriangleCounts.size(); ++LOD)
				TriangleCounts[LOD] += Data.Geometry->LODResources[LOD].Sections.front().IndexCount / 3;
			auto* Tile = NewObject<DWaterZoneTileComponent>(GetOwner(), NAME_None, EObjectFlags::Transient);
			// These render-only components are registered by the zone, outside actor traversal.
			GetOwner()->RemoveOwnedComponent(Tile);
			Tiles.emplace_back(Tile);
			Tile->SetTile(std::move(Data), Material);
			Tile->RegisterComponent();
		}
	}
}
