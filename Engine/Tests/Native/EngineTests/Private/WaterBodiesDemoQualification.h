#pragma once

#include "NativeRenderingEnvironment.h"
#include "EngineTestEnvironment.h"
#include "Actors/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "Tasks/TaskScheduler.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include "Rendering/SkyLightSceneProxy.h"
#include "Asset/AssetCompilingManager.h"
#include "SceneQualificationFrame.h"
#include "CoreMinimal.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "AssetRegistry/Catalog.h"
#include "Modules/ModuleManager.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "WaterBodyActor.h"
#include "GeometryViewTestSupport.h"
#include "SceneImageQualification.h"
#include "WaterSubsystem.h"
#include "WaterZone.h"

static auto QualifyWaterBodiesDemo(Durin::FRendererModule& Renderer, bool bCooked) -> void
{
	using namespace Durin;
	using namespace Durin::Tests;
	Testing::FEngineTestEnvironment Engine;
	ASSERT_TRUE(Engine.InitForRendering(Renderer));
	FSoftObjectPath LevelPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/WaterBodiesDemo.WaterBodiesDemo", LevelPath));
	TStrongObjectPtr<DWorld> World(LoadObject<DWorld>(LevelPath));
	ASSERT_TRUE(World);

	const std::shared_ptr<void> WorldCleanup(nullptr, [&](void*) {
		World->CleanupWorld(); FlushRenderingCommands();
	});
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	auto* Scene = World->GetRenderScene();
	ASSERT_TRUE(Scene);
	auto* Level = World->GetPersistentLevel();
	ASSERT_TRUE(Level);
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
	const auto* Water = World->GetSubsystem<DWaterSubsystem>();
	ASSERT_NE(Water, nullptr);
	constexpr double Seconds = .75;
	constexpr uint32 Size = 257;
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

	// A successful draw can still precede publication of the sky capture.
	// Advance complete frames before both time samples and the dry control.
	FAssetCompilingManager::Get().FinishAllCompilation();
	const auto* SeaBed = Cast<AStaticMeshActor>(Level->FindActorByName("SeaBed"));
	const auto* InlandBed = Cast<AStaticMeshActor>(Level->FindActorByName("InlandBed"));
	ASSERT_TRUE(SeaBed && InlandBed);
	const auto BedsReady = [&] {
		return SeaBed->GetStaticMeshComponent()->HasSceneProxy() && InlandBed->GetStaticMeshComponent()->HasSceneProxy();
	};
	auto* Sky = Cast<ASkyLightActor>(Level->FindActorByName("StudioSky"));
	ASSERT_TRUE(Sky);
	const auto Status = Sky->GetSkyLightComponent()->GetUpdateStatus();
	ASSERT_TRUE(Status);
	const auto SkyReady = [&] { return Status->State.load() == ESkyLightUpdateState::Ready; };
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
	do
	{
		ProcessThreadUntilIdle();
		if (bCooked) PumpCookedMeshLoadManager();
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		World->Tick({});
		EnqueueRenderCommand("WaterDemoSky", [&](FRHICommandListImmediate& Commands) {
			FSceneQualificationFrame Frame(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
		});
		FlushRenderingCommands();
		if (!SkyReady() || !BedsReady()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	} while ((!SkyReady() || !BedsReady()) && std::chrono::steady_clock::now() < Deadline);
	ASSERT_TRUE(SkyReady());
	ASSERT_TRUE(BedsReady());
	const auto Target = FRHITextureCreateDesc::Create2D("WaterBodiesDemo", Size, Size, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	const auto Capture = [&](double Time, FByteBuffer& Color) {
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = Size;
		View.MaterialTimeSeconds = Time;
		View.ProjectionMatrix[0][0] = 1. / ViewHalfWidth;
		View.ProjectionMatrix[1][1] = -1. / ViewHalfWidth;
		View.ProjectionMatrix[2][2] = .125;
		View.ProjectionMatrix[3][2] = .5;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Target, &Color), ERenderViewResult::Success);
		ASSERT_EQ(Color.size(), Size * Size * 4u);
	};
	FByteBuffer WetColor, LaterColor, DryColor;
	ASSERT_NO_FATAL_FAILURE(Capture(Seconds, WetColor));
	ASSERT_NO_FATAL_FAILURE(Capture(2.5, LaterColor));
	EXPECT_NE(WetColor, LaterColor);
	const auto PixelForPoint = [](FVector2 Point) {
		const auto ToPixel = [](double Value) { return uint32((Value / ViewHalfWidth + 1.) * .5 * Size); };
		return ToPixel(-Point.y) * Size + ToPixel(Point.x);
	};
	const auto WorldForPixel = [](uint32 Pixel) {
		const auto ToWorld = [](uint32 Coordinate) { return (2. * (Coordinate + .5) / Size - 1.) * ViewHalfWidth; };
		return FVector3(ToWorld(Pixel % Size), -ToWorld(Pixel / Size), 0);
	};
	const auto DifferentColor = [](const FByteBuffer& A, const FByteBuffer& B, uint32 Pixel) {
		return std::memcmp(A.data() + Pixel * 4, B.data() + Pixel * 4, 3) != 0;
	};
	for (const auto& [Point, Body] : Samples)
	{
		const uint32 Pixel = PixelForPoint(Point);
		for (double Time : {Seconds, 2.5})
		{
			const auto Query = Water->QueryWater(WorldForPixel(Pixel), Time);
			ASSERT_TRUE(Query) << Point.x << ", " << Point.y;
			EXPECT_EQ(Query->Body, Body);
		}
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

	ASSERT_TRUE(Level->DestroyActor(Zone));
	World->Tick({});
	const auto QueryWithoutZone = Water->QueryWater({1.5, -9, 0}, Seconds);
	ASSERT_TRUE(QueryWithoutZone);
	EXPECT_EQ(QueryWithoutZone->Body, River->GetWaterBody());
	ASSERT_NO_FATAL_FAILURE(Capture(Seconds, DryColor));
	for (const FVector2 Point : RiverPoints)
	{
		const uint32 Pixel = PixelForPoint(Point);
		EXPECT_TRUE(DifferentColor(WetColor, DryColor, Pixel)) << Point.x << ", " << Point.y;
	}
	for (const auto& Sample : Samples)
	{
		const auto Point = Sample.first;
		const auto Pixel = PixelForPoint(Point);
		EXPECT_TRUE(DifferentColor(WetColor, DryColor, Pixel)) << Point.x << ", " << Point.y;
		EXPECT_TRUE(DifferentColor(LaterColor, DryColor, Pixel)) << Point.x << ", " << Point.y;
	}
	ASSERT_TRUE(Level->DestroyActor(River));
	World->Tick({});
	const auto QueryWithoutRiver = Water->QueryWater({1.5, -9, 0}, Seconds);
	ASSERT_TRUE(QueryWithoutRiver);
	EXPECT_EQ(QueryWithoutRiver->Body, Ocean->GetWaterBody());

	const auto Frames = Testing::CreateTestFixtureDirectory("WaterDemoFrames");
	CheckSceneImage(Frames / "wet-075.rgba8", WetColor, ESceneCaptureFormat::SRGBA8);
	CheckSceneImage(Frames / "wet-250.rgba8", LaterColor, ESceneCaptureFormat::SRGBA8);
	CheckSceneImage(Frames / "dry.rgba8", DryColor, ESceneCaptureFormat::SRGBA8);
}
