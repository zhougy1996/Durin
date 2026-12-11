#include "CoreMinimal.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EngineTestSupport.h"
#include "LightSceneTestSupport.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "PreDisplayReadbackTestSupport.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Shader/ShaderData.h"
#include "Threading/TaskRuntime.h"
#include "VulkanEngineTestSupport.h"
#include "WaterBodyActor.h"
#include "WaterRenderingTestSupport.h"
#include "WaterSubsystem.h"
#include "WaterZone.h"

TEST(FCookedWaterBodiesDemoVulkanTests, LoadsAndDrawsTheSandboxWaterBodies)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using namespace Durin::Tests::Water;
	const auto* Directory = std::getenv("DURIN_WATER_DEMO_COOK_DIR");
	ASSERT_TRUE(Directory && *Directory) << "Set DURIN_WATER_DEMO_COOK_DIR to the Sandbox Cook directory.";
	const auto Cook = std::filesystem::absolute(Directory);
	Testing::InitializeAssetSystemForTests();
	const std::array MountDefinitions{
		FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine, .Root = Cook / "Engine", .bAutoScan = true},
		FMountPoint{.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject, .Root = Cook / "Game", .bAutoScan = true},
		FMountPoint{.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension, .Root = Cook / "Plugins/Water", .bAutoScan = true}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	ASSERT_NE(FModuleManager::Get().LoadModule("Water"), nullptr);
	const auto ShaderData = InitializeShaderData(FShaderDataConfiguration::Cooked(Cook));
	ASSERT_TRUE(ShaderData) << (ShaderData ? "" : ShaderData.error());
	const std::shared_ptr<void> ShaderCleanup(nullptr, [](void*) { ShutdownShaderData(); });
	const bool OwnScheduler = !IsTaskSchedulerRunning();
	if (OwnScheduler) ASSERT_TRUE(InitializeTaskScheduler(2));
	const std::shared_ptr<void> SchedulerCleanup(nullptr, [OwnScheduler](void*) { if (OwnScheduler) ShutdownTaskScheduler(); });
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	RHIInit(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("CookedWaterBodiesDemo");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup RenderCleanup(Lifecycle);
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Cook));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	InitializeAssetCompilingManager();
	const std::shared_ptr<void> AssetCleanup(nullptr, [](void*) { ShutdownAssetCompilingManager(); });
	ASSERT_TRUE(InitializeCookedMeshLoadManager());
	const std::shared_ptr<void> MeshCleanup(nullptr, [](void*) { ShutdownCookedMeshLoadManager(); });

	FSoftObjectPath LevelPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/WaterBodiesDemo.WaterBodiesDemo", LevelPath));
	TStrongObjectPtr<DWorld> World(LoadObject<DWorld>(LevelPath));
	ASSERT_TRUE(World);
	FSceneTestOwner Scene;
	const std::shared_ptr<void> WorldCleanup(nullptr, [&](void*) {
		World->CleanupWorld(); World->SetRenderScene(nullptr); Scene.Reset(); FlushRenderingCommands();
	});
	World->SetWorldType(EWorldType::Game);
	World->InitializeSubsystems();
	auto* Level = World->GetPersistentLevel();
	ASSERT_TRUE(Level && World->SetRootLevel(Level));
	World->SetRenderScene(Scene.Get());
	const auto* Ocean = Cast<AOceanActor>(Level->FindActorByName("Ocean"));
	const auto* Lake = Cast<ALakeActor>(Level->FindActorByName("Lake"));
	auto* River = Cast<ARiverActor>(Level->FindActorByName("River"));
	auto* Zone = Cast<AWaterZoneActor>(Level->FindActorByName("WaterZone"));
	ASSERT_TRUE(Ocean && Lake && River && Zone);
	ASSERT_TRUE(Level->FindActorByName("CoastOverview"));
	ASSERT_TRUE(Level->FindActorByName("RiverMouth"));
	const auto OceanSpectrum = Ocean->GetWaterBody()->GetWaveSpectrum();
	const auto LakeSpectrum = Lake->GetWaterBody()->GetWaveSpectrum();
	ASSERT_TRUE(OceanSpectrum && LakeSpectrum);
	const auto ActiveWaves = [](const FWaterWaveSpectrum& Spectrum) {
		return std::ranges::count_if(Spectrum.Waves, [](const auto& Wave) { return Wave.Amplitude > 0; });
	};
	EXPECT_EQ(ActiveWaves(*OceanSpectrum), 12);
	EXPECT_EQ(ActiveWaves(*LakeSpectrum), 8);
	World->Tick({});
	ASSERT_TRUE(Zone->GetZone()->GetDiagnostic().empty()) << Zone->GetZone()->GetDiagnostic();
	ASSERT_GT(Zone->GetZone()->GetTileSectionCount(), 0u);
	const auto* Water = World->GetSubsystem<DWaterSubsystem>();
	ASSERT_NE(Water, nullptr);
	constexpr double Seconds = .75;
	constexpr uint32 Size = 257;
	// This framing puts the two river sections at x = -16 on different LODs.
	constexpr double ViewHalfWidth = Size / 9.;
	const std::array Samples{
		std::pair{FVector2(12, 0), static_cast<const DWaterBodyComponent*>(Ocean->GetWaterBody())},
		std::pair{FVector2(-18, 12), static_cast<const DWaterBodyComponent*>(Lake->GetWaterBody())},
		std::pair{FVector2(-14, -10.6), static_cast<const DWaterBodyComponent*>(River->GetWaterBody())},
		std::pair{FVector2(1.5, -9), static_cast<const DWaterBodyComponent*>(River->GetWaterBody())}};
	const auto Inland = Water->QueryWater({-28, -3, 0}, Seconds);
	EXPECT_FALSE(Inland);
	const auto Upstream = Water->QueryWater({-19, -12, 0}, Seconds);
	const auto IntoBend = Water->QueryWater({-20, -11.7, 0}, Seconds);
	const auto OutOfBend = Water->QueryWater({-18, -11.7, 0}, Seconds);
	const auto Mouth = Water->QueryWater({1.5, -9, 0}, Seconds);
	ASSERT_TRUE(Upstream && IntoBend && OutOfBend && Mouth);
	EXPECT_LT(IntoBend->FlowVelocity.y, 0.);
	EXPECT_GT(OutOfBend->FlowVelocity.y, 0.);
	EXPECT_FALSE(Water->QueryWater({-25, -8.05, 0}, Seconds));
	EXPECT_EQ(Mouth->Body, River->GetWaterBody());
	EXPECT_GT(Upstream->SurfacePosition.z, Mouth->SurfacePosition.z);
	EXPECT_GT(Upstream->FlowVelocity.x, Mouth->FlowVelocity.x);

	FSoftObjectPath MaterialPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Plugins/Water/Materials/WaterZoneSurface.WaterZoneSurface", MaterialPath));
	auto* Material = LoadObject<DMaterialInterface>(MaterialPath);
	ASSERT_NE(Material, nullptr);
	const auto Feature = FSceneInterface::GetDefaultFeatureLevel();
	Material->CacheResourceShadersForRendering(Feature, EMaterialShaderPrecompileMode::Synchronous);
	const auto Map = Material->GetGameThreadShaderMap(Feature);
	ASSERT_TRUE(Map) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics(Feature));
	EXPECT_FALSE(Map->HasAuthoredTranslation());

	const auto Target = FRHITextureCreateDesc::Create2D("CookedWaterDemo", Size, Size, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	const auto Capture = [&](EViewLODMode Mode, FByteBuffer& Color, FRDGCapture& Graph,
		std::array<std::optional<uint32>, 2>* RiverSeamLODs = nullptr) {
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = Size;
		View.UnconstrainedViewRect.Height = Size;
		View.MaterialTimeSeconds = Seconds;
		View.DepthConvention = ESceneDepthConvention::ReversedZ;
		View.Settings.Mode.LODMode = Mode;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.ProjectionMatrix[0][0] = 1. / ViewHalfWidth;
		View.ProjectionMatrix[1][1] = -1. / ViewHalfWidth;
		View.ProjectionMatrix[2][2] = .125;
		View.ProjectionMatrix[3][2] = .5;
		View.PreDisplay = [&](FRDGBuilder& Builder, const FPreDisplayInputs& Inputs) {
			return AddPreDisplayReadbackPass(Builder, Inputs, &Color);
		};
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {}, {}, &Graph), ERenderViewResult::Success);
		ASSERT_EQ(Color.size(), Size * Size * 8u);
		if (RiverSeamLODs)
		{
			EnqueueRenderCommand("InspectDemoRiverLOD", [&](FRHICommandListImmediate& Commands) {
				FSceneView SceneView(View);
				SceneView.SetViewRectangle(View.UnconstrainedViewRect);
				const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Scene->GetPrimitiveSceneInfos(),
					SceneView, ERasterMode::Solid, ERenderPreparationMode::Full);
				for (const auto& Mesh : Prepared.Primitives)
				{
					const auto& Bounds = Mesh.WorldBounds;
					if (!Mesh.StaticMeshes || Bounds.Min.y >= -9 || Bounds.Max.y <= -12 || Bounds.Max.y >= -5) continue;
					if (std::abs(Bounds.Max.x + 16) < .001) (*RiverSeamLODs)[0] = Mesh.SelectedLODIndex;
					if (std::abs(Bounds.Min.x + 16) < .001) (*RiverSeamLODs)[1] = Mesh.SelectedLODIndex;
				}
			});
			FlushRenderingCommands();
		}
	};
	FRDGCapture WetGraph, AutomaticGraph, OceanGraph, DryGraph;
	FByteBuffer WetColor, AutomaticColor, OceanColor, DryColor;
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, WetColor, WetGraph));
	EXPECT_EQ(std::ranges::count(WetGraph.Passes, "Water.NearestDepth", &FRDGPassCapture::Name), 1);
	EXPECT_EQ(std::ranges::count(WetGraph.Passes, "Water.Shading", &FRDGPassCapture::Name), 1);
	std::array<std::optional<uint32>, 2> RiverSeamLODs;
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::Automatic, AutomaticColor, AutomaticGraph, &RiverSeamLODs));
	EXPECT_EQ(RiverSeamLODs[0], 1u);
	EXPECT_EQ(RiverSeamLODs[1], 0u);
	const auto PixelForPoint = [](FVector2 Point) {
		const auto ToPixel = [](double Value) { return uint32((Value / ViewHalfWidth + 1.) * .5 * Size); };
		return ToPixel(-Point.y) * Size + ToPixel(Point.x);
	};
	const auto DifferentColor = [](const FByteBuffer& A, const FByteBuffer& B, uint32 Pixel) {
		return std::memcmp(A.data() + Pixel * 8, B.data() + Pixel * 8, 6) != 0;
	};
	for (const auto& [Point, Body] : Samples)
	{
		const uint32 Pixel = PixelForPoint(Point);
		const auto ToWorld = [](uint32 Coordinate) { return (2. * (Coordinate + .5) / Size - 1.) * ViewHalfWidth; };
		const auto Query = Water->QueryWater({ToWorld(Pixel % Size), -ToWorld(Pixel / Size), 0}, Seconds);
		ASSERT_TRUE(Query) << Point.x << ", " << Point.y;
		EXPECT_EQ(Query->Body, Body);
	}
	const std::array RiverPoints{FVector2(-20, -11.7), FVector2(-18, -11.7), FVector2(-5, -6.95),
		FVector2(-16.5, -11.2), FVector2(-16, -11.2), FVector2(-15.5, -11.2),
		FVector2(-.5, -9), FVector2(0, -9), FVector2(.5, -9)};
	for (const FVector2 Point : RiverPoints)
	{
		const auto Query = Water->QueryWater(FVector3(Point, 0), Seconds);
		ASSERT_TRUE(Query) << Point.x << ", " << Point.y;
		EXPECT_EQ(Query->Body, River->GetWaterBody());
	}
	ASSERT_TRUE(Level->DestroyActor(River));
	World->Tick({});
	const auto OceanAtMouth = Water->QueryWater({1.5, -9, 0}, Seconds);
	ASSERT_TRUE(OceanAtMouth);
	EXPECT_EQ(OceanAtMouth->Body, Ocean->GetWaterBody());
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, OceanColor, OceanGraph));
	const std::array MouthPixels{PixelForPoint({.5, -9}), PixelForPoint({1.5, -9}), PixelForPoint({2.5, -9})};
	EXPECT_TRUE(std::ranges::any_of(MouthPixels, [&](uint32 Pixel) { return DifferentColor(WetColor, OceanColor, Pixel); }));

	ASSERT_TRUE(Level->DestroyActor(Zone));
	World->Tick({});
	const auto QueryWithoutZone = Water->QueryWater({1.5, -9, 0}, Seconds);
	ASSERT_TRUE(QueryWithoutZone);
	EXPECT_EQ(QueryWithoutZone->Body, Ocean->GetWaterBody());
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, DryColor, DryGraph));
	EXPECT_EQ(std::ranges::count(DryGraph.Passes, "Water.Shading", &FRDGPassCapture::Name), 0);
	for (const FVector2 Point : RiverPoints)
	{
		const uint32 Pixel = PixelForPoint(Point);
		EXPECT_TRUE(DifferentColor(WetColor, DryColor, Pixel)) << Point.x << ", " << Point.y;
		EXPECT_TRUE(DifferentColor(AutomaticColor, DryColor, Pixel)) << Point.x << ", " << Point.y;
	}
	for (const auto& Sample : Samples)
		EXPECT_TRUE(DifferentColor(WetColor, DryColor, PixelForPoint(Sample.first))) << Sample.first.x << ", " << Sample.first.y;
}
