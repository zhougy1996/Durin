#pragma once

#include "EngineTestEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "RHIGlobals.h"
#include "CoreMinimal.h"
#include "RHITransition.h"
#include "DObject/Package.h"
#include <gtest/gtest.h>
#include "Actors/VolumetricCloudActor.h"
#include "Actors/DirectionalLightActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "DObject/DObjectGlobals.h"
#include "Modules/ModuleManager.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "SceneQualificationCamera.h"
#include "Texture/VolumeTexture.h"
#include "Window/GenericWindow.h"

namespace Durin
{
	namespace
	{
		auto MakeVolumeAsset(std::string_view Name, uint8 Density)
			-> DVolumeTexture*
		{
			auto* Texture = NewObject<DVolumeTexture>(Durin::GetTransientPackage(), Name);
			FVolumeTextureSourceData Source{
				.Width = 1, .Height = 1, .Depth = 1, .Format = EVolumeTextureFormat::R8_UNORM
			};
			const std::array Voxels{static_cast<std::byte>(Density)};
			EXPECT_TRUE(Source.SetVoxelBytes(Voxels));
			auto Platform = std::make_unique<FVolumeTexturePlatformData>();
			Platform->PixelFormat = EPixelFormat::R8_UNORM;
			Platform->Mips.push_back({.Voxels = FSharedByteBuffer::Take(FByteBuffer{static_cast<std::byte>(Density)}),
				.Width = 1, .Height = 1, .Depth = 1, .RowPitch = 1, .DepthPitch = 1});
			auto PreparedTextureSource = Durin::PrepareVolumeTextureSource(Source);
			EXPECT_TRUE(PreparedTextureSource);
			if (!PreparedTextureSource) return nullptr;
			Texture->SetSource(std::move(*PreparedTextureSource));
			Texture->SetBuildSettings({});
			Texture->SetPlatformData(std::move(Platform));
			Texture->UpdateResource();
			return Texture;
		}

	} // namespace

	inline void QualifyCloudScene(FGenericWindow* Window = nullptr)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		FModuleManager::Get().LoadModule("RenderCore");

		Testing::FScopedRenderingEnvironment Rendering(
			Window ? ERHIInitializationMode::Windowed : ERHIInitializationMode::Headless);
		auto& Renderer = Rendering.GetRenderer();

		struct FSceneLifetime
		{
			Testing::FRenderTestEngine Engine;
			Testing::FEngineTestEnvironment EngineEnv{&Engine};
			DWorld* World = NewObject<DWorld>(&Engine, "VolumetricCloudSceneWorld");
			DVolumetricCloudComponent* Component = nullptr;
			DVolumeTexture* BaseAsset = nullptr;
			DVolumeTexture* DetailAsset = nullptr;

			explicit FSceneLifetime(IRendererModule& Renderer)
				: Engine(Renderer, EWorldType::Game) {}

			~FSceneLifetime()
			{
				FlushRenderingCommands();
				if (Component) Component->UnregisterComponent();
				Engine.SetWorld(nullptr);
				World->CleanupWorld();
				EngineEnv.Reset();
				MarkObjectHierarchyAsGarbage(World);
				if (BaseAsset) MarkAsGarbage(BaseAsset);
				if (DetailAsset) MarkAsGarbage(DetailAsset);
				CollectGarbage(EObjectFlags::Standalone);
				FlushRenderingCommands();
			}
		} Lifetime(Renderer);
		auto* World = Lifetime.World;
		ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
		auto* Scene = World->GetRenderScene();
		ASSERT_NE(Scene, nullptr);
		Lifetime.Engine.SetWorld(World);
		auto* Sun = World->SpawnActor<ADirectionalLightActor>("SceneSun");
		ASSERT_NE(Sun, nullptr);
		Sun->GetLightComponent()->SetCastCloudShadows(true);
		auto* Actor = World->SpawnActor<AVolumetricCloudActor>("SceneCloud");
		ASSERT_NE(Actor, nullptr);
		auto* Component = Lifetime.Component =
			Actor->GetVolumetricCloudComponent();
		auto* BaseAsset = Lifetime.BaseAsset = MakeVolumeAsset("SceneCloudBase", 220);
		auto* DetailAsset = Lifetime.DetailAsset = MakeVolumeAsset("SceneCloudDetail", 0);
		ASSERT_TRUE(BaseAsset && DetailAsset);
		Component->SetBaseDensityTexture(BaseAsset);
		Component->SetDetailDensityTexture(DetailAsset);
		Component->RegisterComponent();

		const auto Render = [&](FRHIViewport* Viewport, FByteBuffer* Pixels) {
			ERenderViewResult Result = ERenderViewResult::RendererResourcesUnavailable;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
				EnqueueRenderCommand("RenderCloudScene", [&](FRHICommandListImmediate& Commands) {
					++GRenderFrameCounterRenderThread;
					Commands.GetExecutor().SubmitBeginFrame();
					if (Viewport) Commands.BeginDrawingViewport(Viewport, nullptr);
					FTextureRHIRef Output = Viewport ? GDynamicRHI->RHIGetViewportBackBuffer(Viewport)
						: GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
							"CloudScene", 96, 64, EPixelFormat::SRGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
								| ETextureCreateFlags::CPUReadback));
					Result = ERenderViewResult::RendererResourcesUnavailable;
					if (Output)
					{
						Renderer.BeginFrame_RenderThread(Commands);
						FSceneViewFamily Family(Scene, Tests::MakeSceneQualificationView(Output->GetSizeX(), Output->GetSizeY()),
							{}, Viewport != nullptr);
						Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Output).Result;
						if (Viewport && Result != ERenderViewResult::Success)
							Commands.Transition({Output, ERHIAccess::Discard, ERHIAccess::Present});
					}
					// Release the acquired image even while resources are pending.
					if (Viewport) Commands.EndDrawingViewport(Viewport, true, false);
					Commands.GetExecutor().SubmitEndFrame();
					if (Pixels && Result == ERenderViewResult::Success)
						EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, *Pixels));
				});
				FlushRenderingCommands();
				if (Result != ERenderViewResult::RendererResourcesPending) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			return Result;
		};

		if (Window)
		{
			auto Viewport = GDynamicRHI->RHICreateViewport({
				.PresentationTarget = {.PlatformTarget = Window->GetPresentationTarget()},
				.SizeX = 96, .SizeY = 64, .PreferredPixelFormat = EPixelFormat::SRGBA8_UNORM,
				.PresentationPolicy = EViewportPresentationPolicy::FramePaced});
			ASSERT_TRUE(Viewport);
			ASSERT_EQ(Render(Viewport, nullptr), ERenderViewResult::Success);
			Window->ReshapeWindow(0, 0, 128, 72);
			GDynamicRHI->RHIResizeViewport(Viewport, 128, 72, false);
			FlushRenderingCommands();
			EXPECT_EQ(Render(Viewport, nullptr), ERenderViewResult::Success);
			return;
		}

		FByteBuffer Disabled, MissingDensity, Enabled, Restored;
		Component->SetEnabled(false);
		ASSERT_EQ(Render(nullptr, &Disabled), ERenderViewResult::Success);
		ASSERT_EQ(Disabled.size(), 96u * 64u * 4u);
		Component->SetEnabled(true);
		Component->SetBaseDensityTexture(nullptr);
		ASSERT_EQ(Render(nullptr, &MissingDensity), ERenderViewResult::Success);
		EXPECT_EQ(MissingDensity, Disabled);
		Component->SetBaseDensityTexture(BaseAsset);
		ASSERT_EQ(Render(nullptr, &Enabled), ERenderViewResult::Success);
		ASSERT_EQ(Enabled.size(), Disabled.size());
		EXPECT_NE(Enabled, Disabled);
		Component->SetEnabled(false);
		ASSERT_EQ(Render(nullptr, &Restored), ERenderViewResult::Success);
		EXPECT_EQ(Restored, Disabled);
	}
} // namespace Durin
