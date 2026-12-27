#include "SkyIrradianceTestSupport.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRenderingEnvironment.h"
#include "Modules/ModuleManager.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Tasks/TaskScheduler.h"
#include "SkyMeshTestSupport.h"
#include "EngineTestEnvironment.h"
#include "Asset/Load.h"
#include "Materials/MaterialInstance.h"
#include "Math/Color.h"
#include "Renderers/DisplayMapping.h"
#include "SceneView.h"
#include <glm/gtc/matrix_transform.hpp>
#include "Actors/SkyLightActor.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetRegistry/Scan.h"
#include "Components/SkyLightComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Image/Image.h"
#include "Misc/MountPathTestSupport.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "SceneTestAccess.h"
#include "Resources/EnvironmentLightingResources.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureSource.h"
#include <glm/gtc/packing.hpp>
#include <cstdio>
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment> Environments;
}

TEST(FMetalSkyLightingTests, CapturedAndSpecifiedSourcesMatchEnergyAcrossBackends)
{
    using namespace Durin;
    Testing::FScopedTaskEnvironment Workers({.bGameThreadExecutor = true});
    InitializeAssetCompilingManager();
    ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
    ASSERT_TRUE(RefreshAssetRegistry());
    ASSERT_TRUE(FModuleManager::Get().LoadModule("TextureCompressor"));
    ASSERT_TRUE(FModuleManager::Get().LoadModule("MeshBuilder"));
    for (const char* BackendName : {"metal", "vulkan"})
    for (const char* Mode : {"inline", "threaded"})
    {
        SCOPED_TRACE(BackendName);
        SCOPED_TRACE(Mode);
        Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", BackendName);
        Testing::FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
        Testing::FScopedRenderingEnvironment Rendering(ResolveRHIBackend(BackendName));
        ASSERT_TRUE(GDynamicRHI->RHIGetCapabilities()->bSupportsSkyLighting);
        EXPECT_TRUE(GDynamicRHI->RHIGetCapabilities()->bSupportsGPUTimestamps);
        auto& Renderer = Rendering.GetRenderer();
        Testing::FEngineTestEnvironment Engine;
        ASSERT_TRUE(Engine.InitForRendering(Renderer));
        auto* World = NewObject<DWorld>();
        AddToRoot(World);
        ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
        auto& Scene = static_cast<FScene&>(*World->GetRenderScene());
        Durin::Testing::FSkyMeshFixture Sky;
        ASSERT_TRUE(Sky.Initialize(*World));
        auto* Light = World->SpawnActor<ASkyLightActor>("Light")->GetSkyLightComponent();
        Sky.SetRadianceColors({2,4,8}, {2,4,8}, {2,4,8}, {0,0,0});
        Light->SetSource(ESkyLightSourceMode::CapturedSky, nullptr);
        Light->SetRefreshPolicy(false, 0.25f);
        bool Ready = false;
        uint64 Request = 0;
        const auto Pump = [&](const std::function<void(FRHICommandListImmediate&)>& Draw = {}) {
            ProcessThreadUntilIdle();
            EnqueueRenderCommand("BeginMetalSkyFrame", [](FRHICommandListImmediate& Cmd) {
                ++GRenderFrameCounterRenderThread;
                Cmd.SwitchPipeline(ERHIPipeline::Graphics);
                Cmd.GetExecutor().SubmitBeginFrame();
            });
            World->Tick({.DeltaSeconds = 0.02f});
            EnqueueRenderCommand("EndMetalSkyFrame", [&](FRHICommandListImmediate& Cmd) {
                Renderer.BeginFrame_RenderThread(Cmd);
                Ready = bool(Scene.EnvironmentLighting->Sky.Published);
                Request = Ready ? Scene.EnvironmentLighting->Sky.Published->Request : 0;
                if (Draw) Draw(Cmd);
                Cmd.GetExecutor().SubmitEndFrame();
            });
            FlushRenderingCommands();
        };
        const auto WaitForReady = [&]() {
            for (int Poll = 0; Poll < 200 && !Ready; ++Poll)
            {
                Pump();
                if (!Ready) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            EXPECT_TRUE(Ready);
            EXPECT_EQ(Light->GetUpdateStatus()->State.load(), ESkyLightUpdateState::Ready);
        };
        const auto CheckEnergy = [&](const FVector3f& Radiance, bool Captured) {
            EnqueueRenderCommand("ReadMetalSkyEnergy", [&](FRHICommandListImmediate& Cmd) {
                ASSERT_TRUE(Scene.EnvironmentLighting->Sky.Published);
                const auto& G = *Scene.EnvironmentLighting->Sky.Published;
                EXPECT_EQ(bool(G.Radiance), Captured);
                EXPECT_EQ(G.Prefiltered->GetNumMips(), 8u);
                const auto Check = [&](FRHITexture* Texture, uint32 Mip, uint32 Face, float Scale) {
                    FByteBuffer Pixels;
                    ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Texture, Mip, Face, Pixels));
                    ASSERT_FALSE(Pixels.empty());
                    for (const size_t Offset : {size_t{0}, (Pixels.size() / 16) * 8, Pixels.size() - 8})
                        for (uint32 Channel = 0; Channel < 3; ++Channel)
                        {
                            uint16 Bits;
                            std::memcpy(&Bits, Pixels.data() + Offset + Channel * 2, 2);
                            EXPECT_NEAR(glm::unpackHalf2x16(uint32(Bits)).x,
                                Radiance[Channel] * Scale, 0.03f);
                        }
                };
                FSkyIrradianceSH Rows{};
                Testing::ReadSkySH(Cmd, G, Rows);
                for (uint32 Face = 0; Face < 6; ++Face)
                {
                    FVector3f Normal(0.f);
                    Normal[Face / 2] = Face % 2 ? -1.f : 1.f;
                    const auto E = Testing::EvaluateSkySH(Rows, Normal);
                    for (uint32 C = 0; C < 3; ++C) EXPECT_NEAR(E[C], Radiance[C] * 3.14159265f, 0.01f);
                    for (uint32 Mip = 0; Mip < 8; ++Mip)
                    {
                        Check(G.Prefiltered, Mip, Face, 1);
                        if (Captured) Check(G.Radiance, Mip, Face, 1);
                    }
                }
            });
            FlushRenderingCommands();
        };
        WaitForReady();
        if (Ready) CheckEnergy({2,4,8}, true);
        // Timing is an explicit diagnostic request, independent of publication.
        EXPECT_LT(Light->GetUpdateStatus()->UpdateMilliseconds.load(), 0.0);
        Light->SetGPUTimeMeasurementEnabled(true);
        const auto RecaptureAndWait = [&] {
            const auto Previous = Request;
            Light->Recapture();
            for (int Poll = 0; Poll < 200 && Request == Previous; ++Poll)
            {
                Pump();
                if (Request == Previous) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            EXPECT_NE(Request, Previous);
        };
        Sky.SetRadianceColors({1,3,5}, {1,3,5}, {1,3,5}, {0,0,0});
        RecaptureAndWait();
        EXPECT_GT(Light->GetUpdateStatus()->CompletedUpdates.load(), 0u);
        EXPECT_GT(Light->GetUpdateStatus()->UpdateMilliseconds.load(), 0.0);
        std::printf("Sky capture %s %s GPU %.3f ms\n", BackendName, Mode,
            double(Light->GetUpdateStatus()->UpdateMilliseconds.load()));
        if (Ready) CheckEnergy({1,3,5}, true);
        Light->SetGPUTimeMeasurementEnabled(false);
        const auto BeforeUntimedCompletion = Light->GetUpdateStatus()->CompletedUpdates.load();
        Light->Recapture();
        for (int Poll = 0; Poll < 200 && Light->GetUpdateStatus()->CompletedUpdates.load() == BeforeUntimedCompletion; ++Poll)
        {
            Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_GT(Light->GetUpdateStatus()->CompletedUpdates.load(), BeforeUntimedCompletion);
        EXPECT_LT(Light->GetUpdateStatus()->UpdateMilliseconds.load(), 0.0);

        // A nonuniform sky catches wrong face indices or cube orientation.
        Sky.SetRadianceColors({4,2,1},{1,1,1},{0.125f,0.25f,0.5f},{0,0,0});
        RecaptureAndWait();
        EnqueueRenderCommand("CheckMetalSkyOrientation",[&](FRHICommandListImmediate& Cmd) {
            ASSERT_TRUE(Scene.EnvironmentLighting->Sky.Published);
            FSkyIrradianceSH Rows{};
            Testing::ReadSkySH(Cmd, *Scene.EnvironmentLighting->Sky.Published, Rows);
            const auto Up = Testing::EvaluateSkySH(Rows, {0, 0, 1});
            const auto Down = Testing::EvaluateSkySH(Rows, {0, 0, -1});
            EXPECT_GT(Up.x, Down.x);
            std::printf("SH9 %s %s zenith %.4f nadir %.4f\n", BackendName, Mode, double(Up.x), double(Down.x));
            const std::array<FVector3f,2> Expected{FVector3f{4,2,1},FVector3f{0.125f,0.25f,0.5f}};
            for(uint32 Index=0;Index<2;++Index)
            {
                FByteBuffer Pixels;
                ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd,Scene.EnvironmentLighting->Sky.Published->Radiance,0,4+Index,Pixels));
                ASSERT_EQ(Pixels.size(),128u*128u*8u);
                for(uint32 Channel=0;Channel<3;++Channel)
                {
                    uint16 Bits;
                    std::memcpy(&Bits,Pixels.data()+(64*128+64)*8+Channel*2,2);
                    EXPECT_NEAR(glm::unpackHalf2x16(uint32(Bits)).x,Expected[Index][Channel],0.01f);
                }
            }
        });
        FlushRenderingCommands();

        // Look straight up through the same material that produced the +Z capture face.
        const auto CheckVisibleSky = [&](FVector3f Radiance) {
            FByteBuffer Pixels;
            FTextureRHIRef Target;
            auto Result = ERenderViewResult::RendererResourcesPending;
            const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            do
            {
                Pump([&](FRHICommandListImmediate& Cmd) {
                    if (!Target)
                        Target = GDynamicRHI->RHICreateTexture(Cmd,
                            FRHITextureCreateDesc::Create2D("VisibleSky", 17, 17, EPixelFormat::SRGBA8_UNORM)
                                .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
                                    | ETextureCreateFlags::CPUReadback));
                    FSceneViewInitOptions View;
                    View.UnconstrainedViewRect = {0, 0, 17, 17};
                    View.ViewMatrix = FMatrix(1.0);
                    View.ProjectionMatrix = glm::perspectiveLH_ZO(glm::half_pi<double>(), 1.0, 1000.0, 0.1);
                    FSceneViewFamily Family(&Scene, View, {});
                    Result = Renderer.RenderViewFamily_RenderThread(Cmd, Family, Target).Result;
                    if (Result == ERenderViewResult::Success)
                        EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Pixels));
                });
                if (Result != ERenderViewResult::RendererResourcesPending) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < Deadline);
            ASSERT_EQ(Result, ERenderViewResult::Success);
            ASSERT_EQ(Pixels.size(), 17u * 17u * 4u);
            constexpr size_t Center = (8 * 17 + 8) * 4;
            std::printf("Visible sky %s %s RGB %d %d %d\n", BackendName, Mode,
                int(Pixels[Center]), int(Pixels[Center + 1]), int(Pixels[Center + 2]));
            const auto Mapped = DisplayMapping::MapSceneLinearToDisplayLinear(Radiance, 0);
            for (uint32 Channel = 0; Channel < 3; ++Channel)
                EXPECT_NEAR(int(Pixels[Center + Channel]), ColorConvert::LinearToSRGB8(Mapped[Channel]), 4);
        };
        CheckVisibleSky({4, 2, 1});

        // An oblique halo exercises all five quadratic terms, including the cross terms.
        const auto Sun = glm::normalize(FVector3f(1, 2, 3));
        Sky.SetColor("ToSun", Sun);
        Sky.SetRadianceColors({0,0,0},{0,0,0},{0,0,0},{16,8,4});
        RecaptureAndWait();
        EnqueueRenderCommand("CheckObliqueSkySH", [&](FRHICommandListImmediate& Cmd) {
            ASSERT_TRUE(Scene.EnvironmentLighting->Sky.Published);
            FSkyIrradianceSH Rows{};
            Testing::ReadSkySH(Cmd, *Scene.EnvironmentLighting->Sky.Published, Rows);
            const FVector3f X(1,0,0), Y(0,1,0), Z(0,0,1);
            float MaxError = 0;
            for (const auto N : {Sun, -Sun, X, -X, Y, -Y, Z, -Z,
                glm::normalize(X+Y), glm::normalize(Y+Z), glm::normalize(Z+X)})
            {
                // Integrate max(dot(d, Sun), 0)^16 against the first three Legendre bands.
                const float A = glm::dot(N, Sun);
                const float E = 0.5f * glm::pi<float>() * (1.f/17 + 2*A/18
                    + (5.f/16) * (3.f/19 - 1.f/17) * (3*A*A - 1));
                const auto Expected = FVector3f(16,8,4) * std::max(0.f, E);
                const auto Actual = Testing::EvaluateSkySH(Rows, N);
                for (uint32 C = 0; C < 3; ++C)
                    MaxError = std::max(MaxError, std::abs(Actual[C] - Expected[C]));
            }
            std::printf("SH9 %s %s oblique halo max error %.5f\n", BackendName, Mode, double(MaxError));
            EXPECT_LT(MaxError, 0.05f);
        });
        FlushRenderingCommands();

        // An ordinary HDR asset uses RGBA32F source sampling through the same path.
        const std::array<float,4> Pixel{0.25f,0.5f,1.0f,1.0f};
        FByteBuffer Bytes(8*4*sizeof(Pixel));
        for(size_t Offset=0;Offset<Bytes.size();Offset+=sizeof(Pixel))
            std::memcpy(Bytes.data()+Offset,Pixel.data(),sizeof(Pixel));
        auto Panorama=Image::FImage::TryCreate({.Width=8,.Height=4,
            .Format=Image::ERawImageFormat::RGBA32F,.GammaSpace=Image::EImageGammaSpace::Linear},std::move(Bytes));
        ASSERT_TRUE(Panorama);
        FTextureSource Source;
        ASSERT_TRUE(Source.InitLongLatCube(Panorama->GetView(), 4));
        auto* Cube=NewObject<DTextureCube>(World,"SpecifiedSkyCube");
        Cube->SetSource(std::move(Source));
        Cube->SetBuildSettings(ETextureCubeSourceLayout::EquirectangularPanorama,32,0,8,4,false,ETextureCubeOutput::HDR);
        Cube->BeginCachePlatformData();
        ASSERT_TRUE(Cube->FinishCachePlatformData());
        EXPECT_EQ(Cube->GetPixelFormat(), EPixelFormat::RGBA32_FLOAT);
        Cube->UpdateResource();
        FlushRenderingCommands();
        ProcessThreadUntilIdle();
        EnqueueRenderCommand("InspectSpecifiedSkySource", [&](FRHICommandListImmediate&) {
            const auto* Texture=Cube->GetTextureReferenceRHI()->GetReferencedTexture_RenderThread();
            EXPECT_NE(Texture,nullptr);
            if(Texture) EXPECT_EQ(Texture->GetFormat(),EPixelFormat::RGBA32_FLOAT);
        });
        FlushRenderingCommands();
        Light->SetSource(ESkyLightSourceMode::SpecifiedCube, Cube);
        Ready = false;
        WaitForReady();
        if (Ready) CheckEnergy({0.25f,0.5f,1.0f}, false);

        FSoftObjectPath MaterialPath;
        ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Materials/DefaultCubeSky.DefaultCubeSky", MaterialPath));
        auto* Parent = LoadObject<DMaterial>(MaterialPath);
        ASSERT_NE(Parent, nullptr);
        Parent->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
        auto* CubeSky = DMaterialInstanceDynamic::Create(Parent);
        ASSERT_NE(CubeSky, nullptr);
        ASSERT_TRUE(CubeSky->SetParameterValueByInfo({.Name = FName("SkyTexture")}, FMaterialParameterValue::MakeTextureCube(Cube)));
        ASSERT_TRUE(Sky.Actor->GetStaticMeshComponent()->SetMaterial(CubeSky));
        CheckVisibleSky({0.25f, 0.5f, 1.0f});

        Light->SetEnabled(false);
        Pump();
        EXPECT_FALSE(Ready);
        Pump();
        EnqueueRenderCommand("VerifyMetalSkyRetirement", [&](FRHICommandListImmediate& Cmd) {
            GDynamicRHI->RHIBlockUntilGPUIdle();
        });
        FlushRenderingCommands();
        Pump();
        EnqueueRenderCommand("CheckMetalSkyRetired", [&](FRHICommandListImmediate&) {
            EXPECT_FALSE(Scene.EnvironmentLighting->Sky.Published);
            EXPECT_FALSE(Scene.EnvironmentLighting->Sky.Job);
        });
        FlushRenderingCommands();
        World->CleanupWorld();
        RemoveFromRoot(World);
        MarkObjectHierarchyAsGarbage(World);
        Engine.Reset();
        CollectGarbage(Durin::EObjectFlags::NoFlags);
        FlushRenderingCommands();

    }
    ShutdownAssetCompilingManager();
}
