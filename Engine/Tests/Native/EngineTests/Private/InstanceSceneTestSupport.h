#pragma once

#include "EngineTestEnvironment.h"
#include "AssetSceneTest.h"
#include "SceneQualificationFrame.h"
#include "Actors/StaticMeshActor.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "DObject/StrongObjectPtr.h"
#include "DynamicRHI.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionIO.h"
#include "Math/Operations.h"
#include "Misc/MountPaths.h"
#include "Modules/ModuleManager.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "SceneViewProjection.h"
#include "StaticMesh/StaticMesh.h"

namespace Durin::Tests
{
	class FMaterialCustomDataVulkanTests : public Testing::FAssetSceneTest
	{
	protected:
		FRendererModule& Renderer = Rendering->GetRenderer();
		Testing::FEngineTestEnvironment Engine;
		TStrongObjectPtr<DWorld> World;
		FSceneInterface* Scene = nullptr;
		DInstancedStaticMeshComponent* Mesh = nullptr;
		FSceneViewInitOptions View;
		FTextureRHIRef Target;

		void SetUp() override
		{
			if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
			ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
			FModuleManager::Get().LoadModuleChecked("MeshBuilder");
			ASSERT_TRUE(RefreshAssetRegistry());
			ASSERT_TRUE(Engine.InitForRendering(Renderer));
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Models/Box.Box", Path));
			auto* Box = LoadObject<DStaticMesh>(Path);
			ASSERT_TRUE(Box);
			FAssetCompilingManager::Get().FinishCompilationForObject(*Box);

			auto* Material = NewObject<DMaterial>();
			auto* Color = NewObject<DMaterialExpressionInstanceCustomData>(Material);
			Color->Id = FGuid::NewGuid();
			Color->ComponentCount = 3;
			Color->DataIndex = 0;
			FMaterialRootInputs Outputs;
			Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Color};
			ASSERT_TRUE(Material->SetStaticProperties({.ShadingModel = EMaterialShadingModel::Unlit}));
			ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Color}, Outputs));
			FAssetCompilingManager::Get().FinishCompilationForObject(*Material);

			World = TStrongObjectPtr<DWorld>(NewObject<DWorld>());
			ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
			Scene = World->GetRenderScene();
			ASSERT_TRUE(Scene);
			auto* Owner = World->SpawnActor<AStaticMeshActor>("InstanceGrid");
			ASSERT_TRUE(Owner);
			Mesh = Cast<DInstancedStaticMeshComponent>(Owner->AddInstanceComponent(
				DInstancedStaticMeshComponent::StaticClass(), "Boxes"));
			ASSERT_TRUE(Mesh);
			Mesh->SetStaticMesh(Box);
			ASSERT_TRUE(Mesh->SetMaterial(Material));
			const auto Bounds = Mesh->GetLocalBounds();
			const auto Extent = Bounds.GetExtent();
			ASSERT_TRUE(Extent.x > 0 && Extent.y > 0 && Extent.z > 0);
			std::array<FStaticMeshRenderInstance, 64> Instances;
			for (uint32 Index = 0; Index < Instances.size(); ++Index)
			{
				auto& Instance = Instances[Index];
				Instance.Id = Index + 1;
				FTransform Transform;
				Transform.Scale3D = FVector3(0.35) / Extent;
				Transform.Translation = FVector3{8, double(Index % 8) - 3.5, double(Index / 8) - 3.5}
					- Bounds.GetCenter() * Transform.Scale3D;
				Instance.LocalToPrimitive = Transform.ToMatrix();
				const auto Tint = Index % 2 ? std::array{0.f, 1.f, 0.f} : std::array{1.f, 0.f, 0.f};
				ASSERT_TRUE(Instance.CustomData.Set(0, Tint));
			}
			ASSERT_TRUE(Mesh->SetRenderInstances(Instances));
			Mesh->RegisterComponent();
			FAssetCompilingManager::Get().FinishAllCompilation();
			View.UnconstrainedViewRect = {0, 0, 256, 256};
			ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(60., 1., 0.1, 100., View.ProjectionMatrix));
			EnqueueRenderCommand("CreateInstanceTarget", [&](FRHICommandListImmediate& Commands) {
				Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("Instances", 256, 256, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
							| ETextureCreateFlags::CPUReadback));
			});
			FlushRenderingCommands();
			ASSERT_TRUE(Target);
		}

		void TearDown() override
		{
			Target = nullptr;
			if (World) World->CleanupWorld();
			FRenderingTest::TearDown();
		}

		auto Draw(FRHICommandListImmediate& Commands) -> ERenderViewResult
		{
			FSceneQualificationFrame Frame(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
			FSceneViewFamily Family(Scene, View);
			return Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result;
		}

		void Capture(FByteBuffer& Pixels)
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
				World->SendAllEndOfFrameUpdates();
				ERenderViewResult Result = ERenderViewResult::RendererResourcesUnavailable;
				EnqueueRenderCommand("CaptureInstances", [&](FRHICommandListImmediate& Commands) {
					Result = Draw(Commands);
					if (Result == ERenderViewResult::Success)
						ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Pixels));
				});
				FlushRenderingCommands();
				if (Result != ERenderViewResult::RendererResourcesPending)
				{
					ASSERT_EQ(Result, ERenderViewResult::Success);
					ASSERT_EQ(Pixels.size(), 256u * 256u * 4u);
					return;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			FAIL() << "Instance scene did not become ready";
		}
	};
}
