#pragma once

#include "EngineTestEnvironment.h"
#include "SandboxSceneTestSupport.h"
#include "SceneQualificationFrame.h"
#include "Actors/DirectionalLightActor.h"
#include "Actors/StaticMeshActor.h"
#include "Asset/Load.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/StrongObjectPtr.h"
#include "DynamicRHI.h"
#include "Engine/World.h"
#include "Math/Operations.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "SceneViewProjection.h"
#include "StaticMesh/StaticMesh.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	inline auto SumRGB(const FByteBuffer& Pixels) -> uint64
	{
		uint64 Sum = 0;
		for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
			Sum += uint8(Pixels[Offset]) + uint8(Pixels[Offset + 1]) + uint8(Pixels[Offset + 2]);
		return Sum;
	}

	struct FBoxScene
	{
		FRendererModule& Renderer;
		DWorld& World;
		FSceneInterface* Scene;
		DDirectionalLightComponent& Light;
		AStaticMeshActor& CenterBox;
		FSceneViewInitOptions View;
		FTextureRHIRef Target;

		auto Draw(FRHICommandListImmediate& Commands, EContactShadowExecutionRoute* Route = nullptr) const -> ERenderViewResult
		{
			FSceneQualificationFrame Frame(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
			FSceneViewFamily Family(Scene, View);
			Family.bCollectPrimaryViewStatistics = Route != nullptr;
			const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
			if (Route && Result.PrimaryViewStatistics) *Route = Result.PrimaryViewStatistics->Shadow.ContactRoute;
			return Result.Result;
		}

		void Capture(FByteBuffer& Pixels, EContactShadowExecutionRoute* Route = nullptr) const
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
				ProcessThreadUntilIdle();
				FAssetCompilingManager::Get().ProcessAsyncTasks();
				World.Tick({.DeltaSeconds = 0.f});
				ERenderViewResult Result = ERenderViewResult::RendererResourcesUnavailable;
				EnqueueRenderCommand("CaptureBoxScene", [&](FRHICommandListImmediate& Commands) {
					Result = Draw(Commands, Route);
					if (Result == ERenderViewResult::Success)
						ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Pixels));
				});
				FlushRenderingCommands();
				if (Result == ERenderViewResult::RendererResourcesPending)
				{
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
					continue;
				}
				ASSERT_EQ(Result, ERenderViewResult::Success);
				ASSERT_EQ(Pixels.size(), size_t(Target->GetSizeX()) * Target->GetSizeY() * 4);
				return;
			} while (std::chrono::steady_clock::now() < Deadline);
			FAIL() << "Box scene did not become ready";
		}
	};

	inline void WithBoxScene(uint32 Width, uint32 Height, const std::function<void(FBoxScene&)>& Run)
	{
		Testing::WithSandboxRenderer(false, [&](FRendererModule& Renderer) {
			Testing::FEngineTestEnvironment Engine;
			ASSERT_TRUE(Engine.InitForRendering(Renderer));
			TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
			ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
			const std::shared_ptr<void> Cleanup(nullptr, [&](void*) {
				World->CleanupWorld();
				FlushRenderingCommands();
			});
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Models/Box.Box", Path));
			auto* Mesh = LoadObject<DStaticMesh>(Path);
			ASSERT_TRUE(Mesh);
			FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);

			auto* Sun = World->SpawnActor<ADirectionalLightActor>("Sun");
			ASSERT_TRUE(Sun);
			FTransform Rotation;
			Rotation.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(125.0, FVector3{0, 1, 0});
			ASSERT_TRUE(Sun->SetActorTransform(Rotation));
			auto* Light = Sun->GetLightComponent();
			Light->SetIntensity(3.0f);
			Light->SetCastShadows(true);
			Light->SetShadowDistance(40.0);

			// A low platform receives shadows from five separated boxes.
			AStaticMeshActor* Center = nullptr;
			for (int Index = -1; Index < 5; ++Index)
			{
				auto* Actor = World->SpawnActor<AStaticMeshActor>();
				ASSERT_TRUE(Actor);
				auto* Component = Actor->GetStaticMeshComponent();
				Component->SetStaticMesh(Mesh);
				const auto Bounds = Component->GetLocalBounds();
				const auto HalfSize = Bounds.GetExtent();
				ASSERT_TRUE(HalfSize.x > 0 && HalfSize.y > 0 && HalfSize.z > 0);
				const bool Floor = Index < 0;
				const FVector3 CenterPoint = Floor ? FVector3{12, 0, -3.25}
					: FVector3{11.0 + Index % 2 * 3, (Index - 2) * 3.0, -1.5};
				FTransform Transform;
				Transform.Scale3D = (Floor ? FVector3{9, 12, 0.25} : FVector3{1, 1, 1.5}) / HalfSize;
				Transform.Translation = CenterPoint - Bounds.GetCenter() * Transform.Scale3D;
				ASSERT_TRUE(Actor->SetActorTransform(Transform));
				if (Index == 2) Center = Actor;
			}
			FAssetCompilingManager::Get().FinishAllCompilation();
			ASSERT_TRUE(World->GetRenderScene());
			FBoxScene Scene{Renderer, *World, World->GetRenderScene(), *Light, *Center, {}, {}};
			Scene.View.UnconstrainedViewRect = {0, 0, Width, Height};
			ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(60., double(Width) / Height,
				0.1, 100., Scene.View.ProjectionMatrix));
			EnqueueRenderCommand("CreateBoxSceneTarget", [&](FRHICommandListImmediate& Commands) {
				Scene.Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("BoxScene", Width, Height, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
							| ETextureCreateFlags::CPUReadback));
			});
			FlushRenderingCommands();
			ASSERT_TRUE(Scene.Target);
			Run(Scene);
		});
	}
}
