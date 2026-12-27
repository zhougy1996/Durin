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
#include "SceneTestAccess.h"
#include "Resources/EnvironmentLightingResources.h"
#include "SceneViewProjection.h"
#include "Tasks/TaskScheduler.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "SceneQualificationFrame.h"
#include "Asset/AssetCompilingManager.h"
#include "DynamicRHI.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "RDG/RDGDiagnostics.h"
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
	auto& Scene = static_cast<FScene&>(*World->GetRenderScene());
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
	auto Capture = [&](const char* Name, bool GPU = true, bool Indirect = true) {
		SCOPED_TRACE(Name);
		FSceneViewRenderOptions Options;
		Options.bEnableGPUCulling = GPU;
		Options.bEnableIndirectDraws = Indirect;
		FByteBuffer Pixels;
		FInstanceCullingCapture Culling;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
		do {
			ProcessThreadUntilIdle();
			FAssetCompilingManager::Get().ProcessAsyncTasks();
			World->Tick({.DeltaSeconds = 0.f});
			EnqueueRenderCommand("Graybox", [&](FRHICommandListImmediate& Cmd) {
				std::optional<Tests::FSceneQualificationFrame> Frame(Cmd);
				Renderer.BeginFrame_RenderThread(Cmd);
				if (!Scene.EnvironmentLighting->Sky.Published && std::string_view(Name) != "nosky") return;
				auto Target = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D("Graybox", Width, Height, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Target);
				FSceneViewFamily Family(&Scene, View, Options);
				Family.bCaptureGraph = true;

				auto Outcome = Renderer.RenderViewFamily_RenderThread(Cmd, Family, Target);
				if (Outcome.Result == ERenderViewResult::RendererResourcesPending) return;
				ASSERT_EQ(Outcome.Result, ERenderViewResult::Success);
				Frame.reset();
				Culling = Outcome.InstanceCulling;
				ASSERT_TRUE(Outcome.GraphCapture);
				const auto HasPass = [&](std::string_view Pass) {
					return std::ranges::count(Outcome.GraphCapture->Passes, Pass, &FRDGPassCapture::Name) == 1;
				};
				EXPECT_TRUE(HasPass("Scene.PostProcess"));
				if (std::string_view(Name) == "instances")
				{
					EXPECT_TRUE(HasPass("Scene.GBuffer.GPUCulling"));
					EXPECT_TRUE(HasPass("MeshDrawCommandStats.Readback"));
				}
				if (View.Settings.DirectionalShadow.bEnabled)
					for (auto Pass : {"Scene.DirectionalShadow.Cascade0", "Scene.DirectionalShadow.Cascade1", "Scene.DirectionalShadow.Cascade2"})
						EXPECT_TRUE(HasPass(Pass)) << Pass;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Pixels));
				Cmd.BlockUntilGPUIdle();
				Cmd.PollTextureReadbacks();
				Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			});
			FlushRenderingCommands();
			if (!Pixels.empty() || testing::Test::HasFatalFailure()) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		} while (std::chrono::steady_clock::now() < Deadline);
		ASSERT_EQ(Pixels.size(), Width * Height * 4);
		if (std::string_view(Name).ends_with("warm")) return;
		ASSERT_NO_FATAL_FAILURE(Tests::CheckSceneImage(Dir / Name, Pixels, Tests::ESceneCaptureFormat::SRGBA8));
		Images.emplace(Name, std::move(Pixels));
		if (std::string_view(Name) == "instances")
		{
			EXPECT_EQ(Culling.IndirectDraws, 1u);
			ASSERT_TRUE(Culling.PollVisibility);
			FGPUCullingVisibilityCounts Counts;
			ASSERT_EQ(Culling.PollVisibility(Counts), ERHIGPUReadbackState::Ready);
			EXPECT_EQ(Counts.Candidates, 64u);
			EXPECT_EQ(Counts.Visible, 32u);
			EXPECT_EQ(Counts.Culled, 32u);
			std::cout << "Graybox indirect=" << Culling.IndirectDraws << " candidates=" << Counts.Candidates
				<< " visible=" << Counts.Visible << " culled=" << Counts.Culled << '\n';
		}
		if (!Indirect)
		{
			EXPECT_EQ(Culling.IndirectDraws, 0u);
			EXPECT_GT(Culling.LocalDirectDraws, 0u);
		}
	};
	ASSERT_NO_FATAL_FAILURE(Capture("warm"));
	ASSERT_NO_FATAL_FAILURE(Capture("lit"));
	ASSERT_NO_FATAL_FAILURE(Capture("direct", false));
	ASSERT_NO_FATAL_FAILURE(Capture("fallback", true, false));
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
	const auto Intensity = Sky->GetSkyLightComponent()->GetIntensity();
	Sky->GetSkyLightComponent()->SetIntensity(0);
	ASSERT_NO_FATAL_FAILURE(Capture("nosky"));
	Sky->GetSkyLightComponent()->SetIntensity(Intensity);
	Picking.View = FSceneView(View);
	Picking.View.SetViewRectangle(View.UnconstrainedViewRect);
	std::shared_ptr<const FHitProxyMap> Map;
	for (int Attempt = 0; Attempt < 200 && !Map; ++Attempt)
	{
		EnqueueRenderCommand("Pick", [&](FRHICommandListImmediate& Cmd) {
			Tests::FSceneQualificationFrame Frame(Cmd);
			Map = Renderer.RenderHitProxies(Cmd, &Scene, Picking);
		});
		FlushRenderingCommands();
		if (!Map) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	ASSERT_TRUE(Map);
	FByteBuffer Ids(Width * Height);
	std::array<uint32, 6> Coverage{};
	const auto& Lit = Images.at("lit");
	for (auto Name : {"repeat", "direct", "fallback"}) EXPECT_TRUE(Lit == Images.at(Name)) << Name;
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
	constexpr uint32 Center = Width * (Height / 2) + Width / 2, Background = Width * 10 + 10;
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

	// The authored actors are single primitives. Use their mesh and material on a
	// transient range straddling both frustum edges so CPU bounds cannot reject it.
	auto* Floor = Cast<AStaticMeshActor>(Level->FindActorByName("Graybox_Floor"))->GetStaticMeshComponent();
	auto* Owner = World->SpawnActor<AStaticMeshActor>("CullingProbe");
	ASSERT_TRUE(Owner);
	auto* Mesh = Cast<DInstancedStaticMeshComponent>(Owner->AddInstanceComponent(
		DInstancedStaticMeshComponent::StaticClass(), "CullingInstances"));
	ASSERT_TRUE(Mesh);
	Mesh->SetStaticMesh(Floor->GetStaticMesh());
	ASSERT_TRUE(Mesh->SetMaterial(Floor->GetMaterial()));
	std::array<FStaticMeshRenderInstance, 64> Instances;
	for (uint32 Index = 0; Index < Instances.size(); ++Index)
	{
		const double X = Index < 32 ? double(Index % 8) * 2 - 7 : (Index % 2 ? -1000. : 1000.);
		Instances[Index] = {Index + 1, Math::TranslationMatrix(FVector3{X, double(Index / 8) * 2 - 3, 2}), {}};
	}
	ASSERT_TRUE(Mesh->SetRenderInstances(Instances));
	Mesh->RegisterComponent();
	ASSERT_NO_FATAL_FAILURE(Capture("instance-warm"));
	ASSERT_NO_FATAL_FAILURE(Capture("instances"));
	ASSERT_NO_FATAL_FAILURE(Capture("unculled", false));
	ASSERT_NO_FATAL_FAILURE(Capture("expanded", true, false));
	EXPECT_TRUE(Images.at("instances") != Images.at("lit"));
	EXPECT_TRUE(Images.at("instances") == Images.at("unculled"));
	EXPECT_TRUE(Images.at("instances") == Images.at("expanded"));
}

TEST(FGrayboxSceneQualificationTests, AuthoredArenaAndInstancedDraws)
{
	Durin::Testing::WithSandboxRenderer(false, QualifyGraybox);
}
