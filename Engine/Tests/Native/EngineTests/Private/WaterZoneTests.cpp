#include "WaterProjectTestSupport.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "CoreMinimal.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "NativeTestSupport.h"
#include "Modules/ModuleManager.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"
#include "Texture/Texture2D.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "WaterBodyActor.h"
#include "Asset/AssetCompilingManager.h"
#include "GeometryViewTestSupport.h"
#include "WaterSubsystem.h"
#include "WaterZone.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FWaterProjectEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

TEST(FWaterZoneTests, RemovingTheZoneChangesTheImageButPreservesWaterQueries)
{
	using namespace Durin;
	using namespace Durin::Tests;
	Durin::FWorldSubsystemRegistration WaterRegistration({.Type = Durin::DWaterSubsystem::StaticClass()});
	const auto GameContent = Testing::GetTestWorkDirectory() / "GameContent";
	std::filesystem::create_directories(GameContent);
	const std::array Definitions{FMountPoint{
		.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
		.Root = std::filesystem::path(FPaths::RootDir()) / "Engine/Plugins/Water/Content", .bAutoScan = true},
		FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine, .Root = FPaths::EngineContentDir()},
		FMountPoint{.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject, .Root = GameContent}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	ASSERT_TRUE(RefreshAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	Testing::FScopedRenderingEnvironment Rendering;
	auto& Renderer = Rendering.GetRenderer();
	InitializeAssetCompilingManager();
	const std::shared_ptr<void> AssetCleanup(nullptr, [](void*) {
		ShutdownAssetCompilingManager();
		CollectGarbage(EObjectFlags::NoFlags);
	});
	FSoftObjectPath MaterialPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Plugins/Water/Materials/WaterZoneSurface.WaterZoneSurface", MaterialPath));
	TStrongObjectPtr<DMaterialInterface> Material(LoadObject<DMaterialInterface>(MaterialPath));
	ASSERT_TRUE(Material);
	DTexture* Detail = nullptr;
	ASSERT_TRUE(Material->GetTextureParameterValue("WaterSurfaceDetailNormal", Detail));
	DTexture* RiverDetail = nullptr;
	ASSERT_TRUE(Material->GetTextureParameterValue("RiverFlowNormal", RiverDetail));
	ASSERT_EQ(RiverDetail, Detail);
	ASSERT_TRUE(Detail && Detail->FinishCachePlatformData());
	FlushRenderingCommands();
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material.Get()));
	// The two controls start on one texture but belong to independent instance slots.
	for (const auto Name : {"WaterSurfaceDetailNormal", "RiverFlowNormal"})
	{
		ASSERT_TRUE(Instance->SetTextureParameterValue(Name, nullptr));
		for (const auto Slot : {"WaterSurfaceDetailNormal", "RiverFlowNormal"})
		{
			FMaterialParameterMetadata Resolved;
			ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Texture, {.Name = Slot}, Resolved));
			EXPECT_EQ(Resolved.Value.GetTexture().Texture.Get(), FName(Slot) == FName(Name) ? nullptr : Detail);
		}
		ASSERT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Texture, {.Name = Name}));
		DTexture* Restored = nullptr;
		ASSERT_TRUE(Instance->GetTextureParameterValue(Name, Restored));
		EXPECT_EQ(Restored, Detail);
	}
	for (const auto Name : {"WaterNearRepeat", "WaterNearSpeed", "WaterNearStrength", "WaterFarRepeat",
		"WaterFarSpeed", "WaterFarStrength", "WaterDetailStart", "WaterDetailLength", "WaterFresnelPower", "WaterGrazingStrength",
		"RiverLargeRepeat", "RiverLargeCycle", "RiverLargeStrength", "RiverSmallRepeat", "RiverSmallCycle",
		"RiverSmallStrength", "RiverFlowSpeed", "RiverFullStrengthSpeed", "RiverNoiseScale", "RiverNoiseAmount"})
	{
		float Value = 0;
		ASSERT_TRUE(Material->GetScalarParameterValue(Name, Value)) << Name;
		ASSERT_TRUE(Instance->SetScalarParameterValue(Name, Value * .5f)) << Name;
		float Override = 0;
		ASSERT_TRUE(Instance->GetScalarParameterValue(Name, Override));
		EXPECT_FLOAT_EQ(Override, Value * .5f);
	}

	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	const std::shared_ptr<void> WorldCleanup(nullptr, [&](void*) {
		World->CleanupWorld(); FlushRenderingCommands();
	});
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	auto* Scene = World->GetRenderScene();
	ASSERT_TRUE(Scene);
	auto* Level = World->GetPersistentLevel();
	const auto* Water = World->GetSubsystem<DWaterSubsystem>();
	ASSERT_NE(Water, nullptr);
	constexpr double Time = .75;
	// Whole noise tiles put the center sample exactly at the river phase origin.
	const FVector2 Center(100008., -199998.);
	auto* Ocean = Level->SpawnActor<AOceanActor>();
	auto* Lake = Level->SpawnActor<ALakeActor>();
	auto* River = Level->SpawnActor<ARiverActor>();
	auto* Actor = Level->SpawnActor<AWaterZoneActor>();
	ASSERT_TRUE(Ocean && Lake && River && Actor);
	ASSERT_TRUE(Ocean->SetActorLocation(FVector3(Center, .4)));
	ASSERT_TRUE(Ocean->GetWaterBody()->SetCoverage({3, 3}));
	Ocean->GetWaterBody()->SetWaveAsset(NewObject<DWaterWaves>());
	ASSERT_TRUE(Lake->SetActorLocation(FVector3(Center, .68)));
	ASSERT_TRUE(Lake->GetWaterBody()->SetBoundary({.Vertices = {{-1.25, -.8}, {-.6, -.8}, {-.6, .8}, {-1.25, .8}}}));
	Lake->GetWaterBody()->SetPriority(1);
	ASSERT_TRUE(River->SetActorLocation(FVector3(Center, 0)));
	ASSERT_TRUE(River->GetWaterBody()->SetPoints({
		{.Position = {-.8, 0, .74}, .Width = .3}, {.Position = {.55, 0, .62}, .Width = .3}}));
	River->GetWaterBody()->SetPriority(2);
	ASSERT_TRUE(Actor->SetActorLocation(FVector3(Center, 0)));
	auto* Zone = Actor->GetZone();
	ASSERT_TRUE(Zone->SetSettings({.TilesPerAxis = 2, .TileSize = 1.5, .CellsPerTile = 16}));
	World->Tick({});
	const auto CheckPoint = [&](double X, const DWaterBodyComponent* Expected) {
		const auto Sample = Water->QueryWater(FVector3(Center + FVector2(X, 0), 0), Time);
		ASSERT_TRUE(Sample) << X;
		EXPECT_EQ(Sample->Body, Expected) << X;
	};
	CheckPoint(-1., Lake->GetWaterBody());
	CheckPoint(-.7, River->GetWaterBody());
	CheckPoint(.53, River->GetWaterBody());
	CheckPoint(.58, Ocean->GetWaterBody());

	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 129;
	View.MaterialTimeSeconds = Time;
	View.ViewLocation = FVector3(Center, 0);
	View.ViewMatrix[3] = FVector4(-Center, 0, 1);
	View.ProjectionMatrix[0][0] = View.ProjectionMatrix[1][1] = 1. / 1.5;
	View.ClearColor = {.8f, .2f, .1f, 1.f};
	const auto Target = FRHITextureCreateDesc::Create2D("WaterZone", 129, 129, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	const auto Capture = [&](FByteBuffer& Pixels) {
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Target, &Pixels), ERenderViewResult::Success);
		ASSERT_EQ(Pixels.size(), 129u * 129u * 4u);
	};
	FAssetCompilingManager::Get().FinishAllCompilation();
	FByteBuffer Wet, Dry;
	ASSERT_NO_FATAL_FAILURE(Capture(Wet));
	ASSERT_TRUE(Level->DestroyActor(Actor));
	World->Tick({});
	ASSERT_NO_FATAL_FAILURE(Capture(Dry));
	EXPECT_NE(Wet, Dry);
	CheckPoint(-1., Lake->GetWaterBody());
	CheckPoint(-.7, River->GetWaterBody());
	CheckPoint(.58, Ocean->GetWaterBody());
}
