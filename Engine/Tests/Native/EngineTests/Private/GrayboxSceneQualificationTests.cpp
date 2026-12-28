#include "EngineTestEnvironment.h"
#include "NativeTestSupport.h"
#include "Actors/SkyLightActor.h"
#include "Actors/StaticMeshActor.h"
#include "Asset/Load.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HitProxy.h"
#include "SceneImageQualification.h"
#include "Math/Operations.h"
#include "SceneViewProjection.h"
#include "Tasks/TaskScheduler.h"
#include "SceneQualificationFrame.h"
#include "Asset/AssetCompilingManager.h"
#include "DynamicRHI.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "SandboxSceneTestSupport.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

static void QualifyGraybox(Durin::FRendererModule& Renderer)
{
	using namespace Durin;
	Testing::FEngineTestEnvironment Engine;
	ASSERT_TRUE(Engine.InitForRendering(Renderer));
	FSoftObjectPath Path;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/GrayboxStage15.GrayboxStage15", Path));
	TStrongObjectPtr<DWorld> World(LoadObject<DWorld>(Path));
	ASSERT_TRUE(World);
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	const std::shared_ptr<void> WorldCleanup(nullptr, [&](void*) {
		World->CleanupWorld();
		FlushRenderingCommands();
	});
	auto* Scene = World->GetRenderScene();
	ASSERT_TRUE(Scene);
	auto* Level = World->GetPersistentLevel();
	ASSERT_TRUE(Level);
	auto* Sky = Cast<ASkyLightActor>(Level->FindActorByName("StudioSkyLight"));
	ASSERT_TRUE(Sky);
	FHitProxyRenderRequest Picking;
	for (auto Name : {"Graybox_Floor", "Graybox_WallEast", "Graybox_WallNorth", "Graybox_WallSouth", "Graybox_WallWest"})
	{
		auto* Actor = Cast<AStaticMeshActor>(Level->FindActorByName(Name));
		ASSERT_TRUE(Actor) << Name;
		Picking.Primitives.push_back({Actor->GetStaticMeshComponent()->GetPrimitiveComponentId().Value, {uint32(Picking.Primitives.size() + 1)}});
	}
	FAssetCompilingManager::Get().FinishAllCompilation();
	constexpr uint32 Width = 640, Height = 360;
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = Width;
	View.UnconstrainedViewRect.Height = Height;
	View.ViewLocation = {-12, -7, 31};
	const auto BuildViewMatrix = [](const FVector3& Location, const FVector3& Forward)
		-> FMatrix
	{
		const FVector3 Right = Math::Normalize(Math::Cross(FVectorConstants::Up, Forward));
		const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
		FMatrix View(1.0);
		View[0][0] = Forward.x;
		View[1][0] = Forward.y;
		View[2][0] = Forward.z;
		View[3][0] = -Math::Dot(Forward, Location);
		View[0][1] = Right.x;
		View[1][1] = Right.y;
		View[2][1] = Right.z;
		View[3][1] = -Math::Dot(Right, Location);
		View[0][2] = Up.x;
		View[1][2] = Up.y;
		View[2][2] = Up.z;
		View[3][2] = -Math::Dot(Up, Location);
		return View;
	};
	View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Math::Normalize(FVector3{0, 0, 1.5} - View.ViewLocation));
	ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(60., double(Width) / Height, .1, 500000., View.ProjectionMatrix));
	const auto Dir = Testing::CreateTestFixtureDirectory("Graybox");
	std::map<std::string, FByteBuffer> Images;
	constexpr uint32 Center = Width * (Height / 2) + Width / 2;
	auto Capture = [&](const char* Name, const FByteBuffer* Baseline = nullptr) {
		SCOPED_TRACE(Name);
		FByteBuffer Pixels;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
		do {
			ProcessThreadUntilIdle();
			FAssetCompilingManager::Get().ProcessAsyncTasks();
			World->Tick({.DeltaSeconds = 0.f});
			EnqueueRenderCommand("Graybox", [&](FRHICommandListImmediate& Cmd) {
				std::optional<Tests::FSceneQualificationFrame> Frame(Cmd);
				Renderer.BeginFrame_RenderThread(Cmd);
				auto Target = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D("Graybox", Width, Height, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Target);
				FSceneViewFamily Family(Scene, View);
				auto Outcome = Renderer.RenderViewFamily_RenderThread(Cmd, Family, Target);
				if (Outcome.Result == ERenderViewResult::RendererResourcesPending) return;
				ASSERT_EQ(Outcome.Result, ERenderViewResult::Success);
				Frame.reset();
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Pixels));
			});
			FlushRenderingCommands();
			if (testing::Test::HasFatalFailure()) return;
			if (!Pixels.empty())
			{
				ASSERT_EQ(Pixels.size(), Width * Height * 4);
				// The first successful draw can still show the floor without sky lighting.
				if (!Baseline || std::memcmp(Pixels.data() + 4 * Center, Baseline->data() + 4 * Center, 3) != 0) break;
				Pixels.clear();
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		} while (std::chrono::steady_clock::now() < Deadline);
		ASSERT_FALSE(Pixels.empty()) << "Timed out waiting for " << Name;
		ASSERT_NO_FATAL_FAILURE(Tests::CheckSceneImage(Dir / Name, Pixels, Tests::ESceneCaptureFormat::SRGBA8));
		Images.emplace(Name, std::move(Pixels));
	};
	const auto Intensity = Sky->GetSkyLightComponent()->GetIntensity();
	Sky->GetSkyLightComponent()->SetIntensity(0);
	ASSERT_NO_FATAL_FAILURE(Capture("nosky"));
	Sky->GetSkyLightComponent()->SetIntensity(Intensity);
	ASSERT_NO_FATAL_FAILURE(Capture("lit", &Images.at("nosky")));
	View.Settings.DirectionalShadow.bEnabled = false;
	ASSERT_NO_FATAL_FAILURE(Capture("unshadowed"));
	View.Settings.DirectionalShadow.bEnabled = true;
	View.Settings.PostProcess.bEnableFXAA = false;
	ASSERT_NO_FATAL_FAILURE(Capture("noaa"));
	View.Settings.PostProcess.bEnableFXAA = true;
	ASSERT_NO_FATAL_FAILURE(Capture("repeat"));
	View.Settings.PostProcess.ExposureEV = 1.f;
	ASSERT_NO_FATAL_FAILURE(Capture("exposure"));
	View.Settings.PostProcess.ExposureEV = 0.f;
	Picking.View = FSceneView(View);
	Picking.View.SetViewRectangle(View.UnconstrainedViewRect);
	std::shared_ptr<const FHitProxyMap> Map;
	for (int Attempt = 0; Attempt < 200 && !Map; ++Attempt)
	{
		EnqueueRenderCommand("Pick", [&](FRHICommandListImmediate& Cmd) {
			Tests::FSceneQualificationFrame Frame(Cmd);
			Map = Renderer.RenderHitProxies(Cmd, Scene, Picking);
		});
		FlushRenderingCommands();
		if (!Map) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	ASSERT_TRUE(Map);
	FByteBuffer Ids(Width * Height);
	std::array<uint32, 6> Coverage{};
	const auto& Lit = Images.at("lit");
	EXPECT_EQ(Lit, Images.at("repeat"));
	const auto Changed = [&](const char* Name, uint32 Pixel) {
		return std::memcmp(Lit.data() + 4 * Pixel, Images.at(Name).data() + 4 * Pixel, 3) != 0;
	};
	uint32 Shadows = 0, SkyLighting = 0, Edges = 0;
	for (uint32 Pixel = 0; Pixel < Ids.size(); ++Pixel)
	{
		FHitProxyPixel Hit;
		ASSERT_TRUE(Map->ReadPixel(Pixel % Width, Pixel / Width, Hit));
		ASSERT_LT(Hit.Id.Value, Coverage.size());
		++Coverage[Hit.Id.Value];
		Ids[Pixel] = std::byte(Hit.Id.Value);
		if (Hit.Id.Value == 1)
		{
			Shadows += Changed("unshadowed", Pixel);
			SkyLighting += Changed("nosky", Pixel);
		}
		Edges += Changed("noaa", Pixel);
	}
	ASSERT_NO_FATAL_FAILURE(Tests::CheckSceneImage(Dir / "ids", Ids, Tests::ESceneCaptureFormat::PickingId));
	constexpr uint32 Background = Width * 10 + 10;
	EXPECT_EQ(Ids[Center], std::byte{1});
	EXPECT_EQ(Ids[Background], std::byte{0});
	for (auto Count : Coverage) EXPECT_GT(Count, 0u);
	EXPECT_FALSE(Changed("nosky", Background));
	EXPECT_GT(Shadows, 0u);
	EXPECT_GT(SkyLighting, Coverage[1] / 2);
	EXPECT_GT(Edges, 0u);
	for (uint32 Channel = 0; Channel < 3; ++Channel)
	{
		const uint32 Offset = 4 * Center + Channel;
		EXPECT_GT(Images.at("exposure")[Offset], Lit[Offset]);
		EXPECT_LT(Images.at("nosky")[Offset], Lit[Offset]);
	}
	std::cout << "Graybox floor shadow=" << Shadows << " sky=" << SkyLighting << " FXAA=" << Edges << '\n';
}

TEST(FGrayboxSceneQualificationTests, AuthoredArenaLightingAndPicking)
{
	Durin::Testing::WithSandboxRenderer(false, QualifyGraybox);
}
