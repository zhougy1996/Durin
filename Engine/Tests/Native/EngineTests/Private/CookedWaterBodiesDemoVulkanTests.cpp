#include "WorldSceneTestRenderer.h"
#include "NativeRenderingEnvironment.h"
#include "CoreMinimal.h"
#include "Tasks/TaskScheduler.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "AssetRegistry/Catalog.h"
#include "Modules/ModuleManager.h"
#include "LightSceneTestSupport.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeTestSupport.h"
#include "PreDisplayReadbackTestSupport.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Shader/ShaderData.h"
#include "Texture/Texture2D.h"
#include "WaterBodyActor.h"
#include "WaterRenderingTestSupport.h"
#include "WaterNormalCapture.h"
#include "WaterSubsystem.h"
#include "WaterZone.h"
#include <glm/gtc/packing.hpp>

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
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();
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
	FWorldSceneTestRenderer SceneFactory(FSceneInterfaceTestAccess::CreateScene());
	const std::shared_ptr<void> WorldCleanup(nullptr, [&](void*) {
		World->CleanupWorld(); FlushRenderingCommands();
	});
	ASSERT_TRUE(World->InitWorld({.Renderer = &SceneFactory}));
	auto* Scene = static_cast<FScene*>(World->GetRenderScene());
	auto* Level = World->GetPersistentLevel();
	ASSERT_TRUE(Level && World->ActivatePersistentLevel());
	auto* Ocean = Cast<AOceanActor>(Level->FindActorByName("Ocean"));
	auto* Lake = Cast<ALakeActor>(Level->FindActorByName("Lake"));
	auto* River = Cast<ARiverActor>(Level->FindActorByName("River"));
	auto* Zone = Cast<AWaterZoneActor>(Level->FindActorByName("WaterZone"));
	ASSERT_TRUE(Ocean && Lake && River && Zone);
	ASSERT_GT(River->GetWaterBody()->GetMouthBlendWidth(), 0.);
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
	FSoftObjectPath DetailPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Plugins/Water/Textures/WaterSurfaceDetailNormal.WaterSurfaceDetailNormal", DetailPath));
	auto* DetailTexture = LoadObject<DTexture2D>(DetailPath);
	ASSERT_NE(DetailTexture, nullptr);
	DTexture* BoundDetail = nullptr;
	ASSERT_TRUE(Material->GetTextureParameterValue(FName("WaterSurfaceDetailNormal"), BoundDetail));
	EXPECT_EQ(BoundDetail, DetailTexture);
	ASSERT_TRUE(DetailTexture->FinishCachePlatformData());
	FlushRenderingCommands();
	ASSERT_NE(DetailTexture->GetResource(), nullptr);
	const auto Feature = FSceneInterface::GetDefaultFeatureLevel();
	Material->CacheResourceShadersForRendering(Feature, EMaterialShaderPrecompileMode::Synchronous);
	const auto Map = Material->GetGameThreadShaderMap(Feature);
	ASSERT_TRUE(Map) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics(Feature));
	EXPECT_FALSE(Map->HasAuthoredTranslation());

	const auto Target = FRHITextureCreateDesc::Create2D("CookedWaterDemo", Size, Size, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	const auto MakeView = [&](EViewLODMode Mode, double Time, FVector3 ViewOrigin, FVector3 SceneOrigin, double HalfWidth) {
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = Size;
		View.UnconstrainedViewRect.Height = Size;
		View.MaterialTimeSeconds = Time;
		View.ViewLocation = SceneOrigin + ViewOrigin;
		View.ViewMatrix[3] = FVector4(-SceneOrigin, 1);
		View.Settings.Mode.LODMode = Mode;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		if (HalfWidth == 0) HalfWidth = ViewHalfWidth;
		View.ProjectionMatrix[0][0] = 1. / HalfWidth;
		View.ProjectionMatrix[1][1] = -1. / HalfWidth;
		View.ProjectionMatrix[2][2] = .125;
		View.ProjectionMatrix[3][2] = .5;
		return View;
	};
	const auto Capture = [&](EViewLODMode Mode, FByteBuffer& Color, FRDGCapture& Graph,
		std::array<std::optional<uint32>, 4>* RiverSeamLODs = nullptr,
		bool bNormals = false, double Time = .75, FVector3 ViewOrigin = FVector3(0),
		FVector3 SceneOrigin = FVector3(0), double HalfWidth = 0) {
		const auto View = MakeView(Mode, Time, ViewOrigin, SceneOrigin, HalfWidth);
		auto Reads = std::make_shared<Durin::Tests::FPassCapture>();
		if (bNormals) CaptureWaterNormals(*Reads, Color);
		else Reads->PreDisplay = [&](FRDGBuilder& Builder, const FPreDisplayInputs& Inputs) {
			return AddPreDisplayReadbackPass(Builder, Inputs, &Color);
		};
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {}, &Graph, Reads), ERenderViewResult::Success);
		ASSERT_EQ(Color.size(), Size * Size * 8u);
		if (RiverSeamLODs)
		{
			EnqueueRenderCommand("InspectDemoRiverLOD", [&](FRHICommandListImmediate& Commands) {
				FSceneView SceneView(View);
				SceneView.SetViewRectangle(View.UnconstrainedViewRect);
				Scene->UpdateAllPrimitiveSceneInfos();
				const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Scene->GetPrimitiveSceneInfos(),
					SceneView, ERasterMode::Solid, ERenderPreparationMode::Full);
				for (const auto& Mesh : Prepared.Primitives)
				{
					const auto& Bounds = Mesh.WorldBounds;
					if (!Mesh.StaticMeshes) continue;
					if (std::abs(Bounds.Min.x) < .001 && std::abs(Bounds.Max.x - 16) < .001
						&& std::abs(Bounds.Min.y + 16) < .001 && std::abs(Bounds.Max.y) < .001)
						(*RiverSeamLODs)[3] = Mesh.SelectedLODIndex;
					if (Bounds.Min.y >= -9 || Bounds.Max.y <= -12 || Bounds.Max.y >= -5) continue;
					if (std::abs(Bounds.Max.x + 16) < .001) (*RiverSeamLODs)[0] = Mesh.SelectedLODIndex;
					if (std::abs(Bounds.Min.x + 16) < .001) (*RiverSeamLODs)[1] = Mesh.SelectedLODIndex;
					if (std::abs(Bounds.Min.x) < .001 && std::abs(Bounds.Max.x - 3) < .001)
						(*RiverSeamLODs)[2] = Mesh.SelectedLODIndex;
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
	if (const auto* Setting = std::getenv("DURIN_WATER_DEMO_TIMINGS"); Setting && std::string_view(Setting) == "1")
	{
		// The initial capture has established readiness. Measure only the render
		// thread's family call, with neither graph capture nor pixel readback.
		const auto View = MakeView(EViewLODMode::ForceLOD0, Seconds, FVector3(0), FVector3(0), ViewHalfWidth);
		constexpr size_t Warmup = 30;
		std::array<uint64, 120> Times{};
		EnqueueRenderCommand("WaterDemoBaseline", [&](FRHICommandListImmediate& Commands) {
			const auto Output = GDynamicRHI->RHICreateTexture(Commands, Target);
			ASSERT_TRUE(Output);
			for (size_t Index = 0; Index < Warmup + Times.size(); ++Index)
			{
				FGeometryQualificationFrame Frame(Commands);
				Renderer.BeginFrame_RenderThread(Commands);
				FSceneViewFamily Family(Scene, View);
				const auto Start = std::chrono::steady_clock::now();
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Output);
				const auto Elapsed = std::chrono::steady_clock::now() - Start;
				ASSERT_EQ(Result.Result, ERenderViewResult::Success);
				if (Index >= Warmup)
				{
					Times[Index - Warmup] = std::chrono::duration_cast<std::chrono::nanoseconds>(Elapsed).count();
					if (const auto* Work = RendererPrivate::GetLastMeshWorkSample())
					{
						EXPECT_EQ(Work->Frame, GRenderFrameCounterRenderThread);
						EXPECT_EQ(Work->StaticHits, 30u);
						EXPECT_EQ(Work->ReceiverCaptures, 0u);
						EXPECT_EQ(Work->ReceiverSectionArrays, 0u);
						EXPECT_EQ(Work->ReceiverMaterialSelections, 0u);
						EXPECT_EQ(Work->DynamicBuilds, 0u);
						EXPECT_EQ(Work->ShaderSelections, 0u);
						EXPECT_EQ(Work->Pipelines, 0u);
						EXPECT_EQ(Work->Bindings, 0u);
					}
				}
			}
		});
		FlushRenderingCommands();
		if (testing::Test::HasFatalFailure()) return;
		std::string Csv = "sample,render_view_family_ns\n";
		for (size_t Index = 0; Index < Times.size(); ++Index)
			Csv += std::format("{},{}\n", Index, Times[Index]);
		const auto Path = Testing::CreateTestFixtureDirectory("WaterDemoBaseline") / "samples.csv";
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Path));
		std::cout << "[WaterDemoBaseline] csv=" << Path.generic_string() << '\n';
	}
	std::array<std::optional<uint32>, 4> RiverSeamLODs;
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::Automatic, AutomaticColor, AutomaticGraph, &RiverSeamLODs));
	EXPECT_EQ(RiverSeamLODs[0], 1u);
	EXPECT_EQ(RiverSeamLODs[1], 0u);
	EXPECT_EQ(RiverSeamLODs[2], 1u);
	EXPECT_EQ(RiverSeamLODs[3], 0u);
	const auto PixelForPoint = [](FVector2 Point) {
		const auto ToPixel = [](double Value) { return uint32((Value / ViewHalfWidth + 1.) * .5 * Size); };
		return ToPixel(-Point.y) * Size + ToPixel(Point.x);
	};
	const auto WorldForPixel = [](uint32 Pixel) {
		const auto ToWorld = [](uint32 Coordinate) { return (2. * (Coordinate + .5) / Size - 1.) * ViewHalfWidth; };
		return FVector3(ToWorld(Pixel % Size), -ToWorld(Pixel / Size), 0);
	};
	const auto DifferentColor = [](const FByteBuffer& A, const FByteBuffer& B, uint32 Pixel) {
		return std::memcmp(A.data() + Pixel * 8, B.data() + Pixel * 8, 6) != 0;
	};
	for (const auto& [Point, Body] : Samples)
	{
		const uint32 Pixel = PixelForPoint(Point);
		const auto Query = Water->QueryWater(WorldForPixel(Pixel), Seconds);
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

	FRDGCapture NormalGraph;
	FByteBuffer FineRiverNormals;
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, FineRiverNormals, NormalGraph, nullptr, true));
	FByteBuffer MixedNormals;
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::Automatic, MixedNormals, NormalGraph, nullptr, true));
	double MaxLODNormalDelta = 0;
	for (const FVector2 Point : RiverPoints)
	{
		// The mouth transition has separate LOD assertions below.
		if (Point.x > 0) continue;
		const auto Pixel = PixelForPoint(Point);
		const auto Fine = ReadWaterNormal(FineRiverNormals, Pixel);
		// The two-sided material orients normals to the rasterized face.
		EXPECT_GT(std::abs(Fine.z), .9) << Point.x << ", " << Point.y;
		const double Delta = glm::length(Fine - ReadWaterNormal(MixedNormals, Pixel));
		MaxLODNormalDelta = std::max(MaxLODNormalDelta, Delta);
		EXPECT_LT(Delta, .004) << Point.x << ", " << Point.y;
	}
	// Track a patch of actual normal detail across two frames. With a 0.1 s
	// step at 100 pixels/m, even the bend's lateral motion is measurable.
	const auto TrackFlow = [&](FVector2 Center, int ExpectedY, double& Motion) {
		FByteBuffer Before, After;
		constexpr double PixelsPerMeter = 100.;
		constexpr double Step = .1;
		const FVector3 Origin(Center, 0);
		ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, Before, NormalGraph, nullptr,
			true, Seconds, {}, Origin, Size / (2. * PixelsPerMeter)));
		ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, After, NormalGraph, nullptr,
			true, Seconds + Step, {}, Origin, Size / (2. * PixelsPerMeter)));
		const auto Error = [&](int DX, int DY) {
			double Total = 0;
			for (int Y = -20; Y <= 20; ++Y)
				for (int X = -20; X <= 20; ++X)
				{
					const int Pixel = (int(Size) / 2 + Y) * int(Size) + int(Size) / 2 + X;
					const auto Delta = ReadWaterNormal(Before, Pixel) - ReadWaterNormal(After, Pixel + DX - DY * int(Size));
					Total += glm::dot(Delta, Delta);
				}
			return Total;
		};
		const auto Stationary = Error(0, 0);
		double Best = Stationary;
		int BestX = 0, BestY = 0;
		for (int DY = -6; DY <= 6; ++DY)
			for (int DX = -20; DX <= 20; ++DX)
				if (const double Score = Error(DX, DY); Score < Best)
				{
					Best = Score;
					BestX = DX;
					BestY = DY;
				}
		EXPECT_LT(Best, Stationary * .8);
		EXPECT_GT(BestX, 0);
		if (ExpectedY) EXPECT_GT(BestY * ExpectedY, 0);
		Motion = BestX / (PixelsPerMeter * Step);
		std::cout << std::format("River at x={}: displacement ({}, {}) px, error {:.4f} vs stationary {:.4f}\n",
			Center.x, BestX, BestY, Best, Stationary);
	};
	double Incoming = 0, Outgoing = 0, Downstream = 0;
	ASSERT_NO_FATAL_FAILURE(TrackFlow({-25, -10.2}, -1, Incoming));
	ASSERT_NO_FATAL_FAILURE(TrackFlow({-12, -10.1}, 1, Outgoing));
	ASSERT_NO_FATAL_FAILURE(TrackFlow({-4, -9}, 0, Downstream));
	EXPECT_GT(Incoming, Downstream);
	EXPECT_GT(Outgoing, Downstream);
	std::cout << std::format("River max LOD normal delta {:.6f}\n", MaxLODNormalDelta);

	const std::array Crossings{
		std::array{FVector2(2.9, -9), FVector2(3.1, -9)},
		std::array{FVector2(1.5, -11.7), FVector2(1.5, -11.9)},
		std::array{FVector2(1.5, -6.3), FVector2(1.5, -6.1)}};
	double MaxMouthLODNormalDelta = 0;
	for (double Time : {.25, .75, 1.5})
	{
		for (const FVector2 Point : {FVector2(3, -9), FVector2(1.5, -11.8), FVector2(1.5, -6.2), FVector2(1.5, -9)})
		{
			const auto Base = River->GetWaterBody()->QueryBase(Point);
			const auto Direct = River->GetWaterBody()->QueryWater(FVector3(Point, 0), Time);
			const auto Owned = Water->QueryWater(FVector3(Point, 0), Time);
			ASSERT_TRUE(Base && Direct && Owned);
			for (const auto* Sample : {&*Direct, &*Owned})
			{
				EXPECT_EQ(Sample->Body, River->GetWaterBody());
				EXPECT_EQ(Sample->BasePosition, Base->BasePosition);
				EXPECT_EQ(Sample->BaseNormal, Base->BaseNormal);
				EXPECT_EQ(Sample->SurfacePosition, Base->BasePosition);
				EXPECT_EQ(Sample->SurfaceNormal, Base->BaseNormal);
				EXPECT_EQ(Sample->FlowVelocity, Base->FlowVelocity);
			}
		}
		FByteBuffer FineNormal, MixedNormal;
		ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, FineNormal, NormalGraph, nullptr, true, Time));
		ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::Automatic, MixedNormal, NormalGraph, nullptr, true, Time));
		for (double X : {.5, 1.5})
		{
			const uint32 Pixel = PixelForPoint({X, -9});
			const double Delta = glm::length(ReadWaterNormal(FineNormal, Pixel) - ReadWaterNormal(MixedNormal, Pixel));
			MaxMouthLODNormalDelta = std::max(MaxMouthLODNormalDelta, Delta);
			EXPECT_LT(Delta, .025);
		}
		for (const auto& Crossing : Crossings)
		{
			const uint32 Inside = PixelForPoint(Crossing[0]), Outside = PixelForPoint(Crossing[1]);
			for (const uint32 Pixel : {Inside, Outside})
			{
				const auto Position = WorldForPixel(Pixel);
				const auto Query = Water->QueryWater(Position, Time);
				const auto Sea = Ocean->GetWaterBody()->QueryWater(Position, Time);
				ASSERT_TRUE(Query && Sea);
				if (Pixel == Inside) EXPECT_EQ(Query->Body, River->GetWaterBody());
				else EXPECT_EQ(Query->Body, Ocean->GetWaterBody());
				const double NormalDelta = glm::length(ReadWaterNormal(FineNormal, Pixel) - ReadWaterNormal(MixedNormal, Pixel));
				MaxMouthLODNormalDelta = std::max(MaxMouthLODNormalDelta, NormalDelta);
				EXPECT_LT(NormalDelta, .025);
			}
			EXPECT_LT(glm::length(ReadWaterNormal(MixedNormal, Inside) - ReadWaterNormal(MixedNormal, Outside)), .085);
		}
	}
	std::cout << std::format("River mouth: max LOD normal delta {:.6f}\n", MaxMouthLODNormalDelta);

	ASSERT_TRUE(Level->DestroyActor(River));
	World->Tick({});
	const auto OceanAtMouth = Water->QueryWater({1.5, -9, 0}, Seconds);
	ASSERT_TRUE(OceanAtMouth);
	EXPECT_EQ(OceanAtMouth->Body, Ocean->GetWaterBody());
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, OceanColor, OceanGraph));
	const std::array MouthPixels{PixelForPoint({.5, -9}), PixelForPoint({1.5, -9}), PixelForPoint({2.5, -9})};
	EXPECT_TRUE(std::ranges::any_of(MouthPixels, [&](uint32 Pixel) { return DifferentColor(WetColor, OceanColor, Pixel); }));

	// Remove geometric waves to isolate the material's micro ripples on ocean and lake.
	Ocean->GetWaterBody()->SetWaveAsset(nullptr);
	Lake->GetWaterBody()->SetWaveAsset(nullptr);
	World->Tick({});
	FByteBuffer FirstDetailNormal, LaterDetailNormal, MixedDetailNormal, MovedViewDetailNormal, FarOriginDetailNormal;
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, FirstDetailNormal, NormalGraph, nullptr, true, .25));
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, LaterDetailNormal, NormalGraph, nullptr, true, 1.5));
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::Automatic, MixedDetailNormal, NormalGraph, nullptr, true, .25));
	// Rebase GPU positions by a nonintegral world offset while keeping the orthographic framing fixed.
	const FVector3 ViewShift(2.375, -3.125, 0);
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, MovedViewDetailNormal, NormalGraph, nullptr, true,
		.25, ViewShift));
	// Both texture periods divide this long translation, so the far-origin image must keep its detail and phase.
	const FVector3 FarOrigin(1207959552., -1207959552., 0);
	const std::array<AActor*, 3> WaterActors{Ocean, Lake, Zone};
	for (auto* Actor : WaterActors) Actor->AddActorWorldOffset(FarOrigin);
	World->Tick({});
	ASSERT_NO_FATAL_FAILURE(Capture(EViewLODMode::ForceLOD0, FarOriginDetailNormal, NormalGraph, nullptr, true,
		.25, ViewShift, FarOrigin));
	for (auto* Actor : WaterActors) Actor->AddActorWorldOffset(-FarOrigin);
	World->Tick({});
	for (const FVector2 Point : {FVector2(12, 0), FVector2(-18, 12)})
	{
		const uint32 Pixel = PixelForPoint(Point);
		double PeakDetail = 0, PeakMotion = 0;
		// Filtered normals can be almost vertical at individual texels. Measure a patch of each surface.
		for (int Y = -2; Y <= 2; ++Y)
		for (int X = -2; X <= 2; ++X)
		{
			const uint32 Sample = uint32(int(Pixel) + Y * int(Size) + X);
			const auto First = ReadWaterNormal(FirstDetailNormal, Sample);
			EXPECT_GT(std::abs(First.z), .98);
			PeakDetail = std::max(PeakDetail, glm::length(FVector2(First)));
			PeakMotion = std::max(PeakMotion, glm::length(First - ReadWaterNormal(LaterDetailNormal, Sample)));
			EXPECT_LT(glm::length(First - ReadWaterNormal(MixedDetailNormal, Sample)), .003);
			// This ocean patch is within the fully visible detail range of both view origins.
			if (Point.x > 0) EXPECT_LT(glm::length(First - ReadWaterNormal(MovedViewDetailNormal, Sample)), .001);
			EXPECT_LT(glm::length(ReadWaterNormal(MovedViewDetailNormal, Sample) - ReadWaterNormal(FarOriginDetailNormal, Sample)), .001);
		}
		EXPECT_GT(PeakDetail, .008) << Point.x << ", " << Point.y;
		EXPECT_GT(PeakMotion, .01) << Point.x << ", " << Point.y;
		const auto Query = Water->QueryWater(WorldForPixel(Pixel), .25);
		ASSERT_TRUE(Query);
		EXPECT_EQ(Query->SurfaceNormal, FVector3(0, 0, 1));
		EXPECT_EQ(Query->SurfacePosition, Query->BasePosition);
	}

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
