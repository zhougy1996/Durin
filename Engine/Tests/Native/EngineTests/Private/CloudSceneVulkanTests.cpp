#include "EngineTestEnvironment.h"
#include "CloudCandidateTestSupport.h"
#include "DynamicRHI.h"
#include "VulkanRenderingTest.h"
#include "Actors/VolumetricCloudActor.h"
#include "DObject/Package.h"
#include "Components/VolumetricCloudComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "Rendering/VolumetricCloudSceneProxy.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "DObject/DObjectGlobals.h"
#include "RendererModule.h"
#include "RenderResource.h"
#include "RHITextureReference.h"
#include "Renderers/VolumetricCloudScenePreparation.h"
#include "RenderingThread.h"
#include "SceneTestAccess.h"

using FRendererSceneVulkanTests = Durin::Testing::FVulkanRenderingTest;

namespace
{
	class FCloudContractEngine final : public Durin::DEngine
	{
	public:
		FCloudContractEngine()
			: DEngine(Durin::FObjectInitializer::Get())
		{
		}
	};

	struct FCloudObservation
	{
		bool bHasActive = false;
		Durin::FVolumetricCloudSceneSnapshot Active;
		size_t Count = 0;
	};

	auto ObserveClouds(const Durin::FSceneInterface& SceneInterface)
		-> FCloudObservation
	{
		const auto& Scene = static_cast<const Durin::FScene&>(SceneInterface);
		auto Result = std::make_shared<FCloudObservation>();
		Durin::EnqueueRenderCommand("ObserveVolumetricCloud",
			[&Scene, Result](Durin::FRHICommandListImmediate&) {
				Result->bHasActive =
					Scene.GetActiveVolumetricCloud_RenderThread(Result->Active);
				Result->Count = Scene.GetVolumetricCloudCount_RenderThread();
			}
		);
		Durin::FlushRenderingCommands();
		return *Result;
	}

	auto Publish(Durin::FScene& Scene, FCloudCandidate Candidate)
		-> Durin::FVolumetricCloudSceneProxy*
	{
		auto Proxy = std::make_unique<Durin::FVolumetricCloudSceneProxy>(
			Durin::FVolumetricCloudSceneProxyDesc{
				.PersistentId = Candidate.PersistentId,
				.SelectionKey = std::move(Candidate.SelectionKey),
				.HistoryKey = Candidate.HistoryKey,
				.Data = std::move(Candidate.Data)});
		Durin::FVolumetricCloudSceneProxy* Token = Proxy.get();
		return Durin::FSceneInterfaceTestAccess::TryAddVolumetricCloudProxy(Scene, std::move(Proxy)) ? Token : nullptr;
	}
}

TEST_F(FRendererSceneVulkanTests, SceneSelectsPriorityAndStableIdentityAcrossOrderedMutations)
{
	Durin::FRendererModule Factory;
	Durin::FScenePtr Owner = Factory.CreateScene();
	auto& Scene = static_cast<Durin::FScene&>(*Owner);

	EXPECT_EQ(Publish(Scene, MakeCandidate(0, 5, Durin::FGuid(1, 0, 0, 0), "Invalid")), nullptr);
	auto* Token3 = Publish(Scene,
		MakeCandidate(1, 2, Durin::FGuid(3, 0, 0, 0), "C"));
	auto* Token2 = Publish(Scene,
		MakeCandidate(1, 5, Durin::FGuid(2, 0, 0, 0), "B"));
	auto* Token1 = Publish(Scene,
		MakeCandidate(1, 5, Durin::FGuid(1, 0, 0, 0), "A"));
	auto Observation = ObserveClouds(Scene);
	EXPECT_TRUE(Observation.bHasActive);
	EXPECT_EQ(Observation.Count, 3u);
	EXPECT_EQ(Observation.Active.Desc.PersistentId, Durin::FGuid(1, 0, 0, 0));
	const uint64 FirstHistoryKey = Observation.Active.Desc.HistoryKey;

	Durin::FSceneInterfaceTestAccess::TryRemoveVolumetricCloudProxy(Scene, Token1);
	Token1 = Publish(Scene,
		MakeCandidate(2, 5, Durin::FGuid(1, 0, 0, 0), "A2"));
	Observation = ObserveClouds(Scene);
	EXPECT_TRUE(Observation.bHasActive);
	EXPECT_GT(Observation.Active.Desc.HistoryKey, FirstHistoryKey);
	EXPECT_EQ(Observation.Active.Desc.SelectionKey, "A2");

	auto Ineligible = MakeCandidate(3, 5, Durin::FGuid(1, 0, 0, 0), "A3");
	Ineligible.Data.bEligible = false;
	Durin::FSceneInterfaceTestAccess::TryRemoveVolumetricCloudProxy(Scene, Token1);
	Token1 = Publish(Scene, std::move(Ineligible));
	Observation = ObserveClouds(Scene);
	EXPECT_TRUE(Observation.bHasActive);
	EXPECT_EQ(Observation.Active.Desc.PersistentId, Durin::FGuid(2, 0, 0, 0));
	Durin::FSceneInterfaceTestAccess::TryRemoveVolumetricCloudProxy(Scene, Token1);
	Durin::FSceneInterfaceTestAccess::TryRemoveVolumetricCloudProxy(Scene, Token2);
	Durin::FSceneInterfaceTestAccess::TryRemoveVolumetricCloudProxy(Scene, Token3);
	EXPECT_FALSE(ObserveClouds(Scene).bHasActive);

	Durin::FSceneInterfaceTestAccess::ReleaseScene(Owner);
	Durin::FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests,
	SceneSelectsCloudWhenStableTextureReferencesBecomeReady)
{
	Durin::FRendererModule Factory;
	Durin::FScenePtr Owner = Factory.CreateScene();
	auto& Scene = static_cast<Durin::FScene&>(*Owner);
	Durin::FTextureReference BaseReference;
	Durin::FTextureReference DetailReference;
	BaseReference.BeginInit_GameThread();
	DetailReference.BeginInit_GameThread();
	Durin::FlushRenderingCommands();

	auto Candidate = MakeCandidate(
		1, 0, Durin::FGuid(1, 0, 0, 0), "DeferredReadyCloud");
	Candidate.Data.BaseDensityTexture = BaseReference.GetTextureReferenceRHI();
	Candidate.Data.DetailDensityTexture = DetailReference.GetTextureReferenceRHI();
	auto* Token = Publish(Scene, std::move(Candidate));
	EXPECT_FALSE(ObserveClouds(Scene).bHasActive);

	Durin::EnqueueRenderCommand("MakeCloudTexturesReady",
		[&BaseReference, &DetailReference](Durin::FRHICommandListImmediate& Commands) {
			using namespace Durin;
			auto CreateVolume = [&](const char* Name) {
				return GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create3D(Name)
					.SetExtent(1, 1).SetDepth(1).SetFormat(EPixelFormat::R8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource));
			};
			BaseReference.SetReferencedTexture_RenderThread(CreateVolume("CloudBase"));
			DetailReference.SetReferencedTexture_RenderThread(CreateVolume("CloudDetail"));
		});
	Durin::FlushRenderingCommands();

	const FCloudObservation Observation = ObserveClouds(Scene);
	EXPECT_TRUE(Observation.bHasActive);
	EXPECT_EQ(Observation.Active.Desc.PersistentId, Durin::FGuid(1, 0, 0, 0));

	Durin::FSceneInterfaceTestAccess::TryRemoveVolumetricCloudProxy(Scene, Token);
	BaseReference.BeginRelease_GameThread();
	DetailReference.BeginRelease_GameThread();
	Durin::FSceneInterfaceTestAccess::ReleaseScene(Owner);
	Durin::FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, ComponentRegistrationPublishesCompleteIneligibleReplacementAndRemoval)
{
	Durin::FRendererModule Factory;
	FCloudContractEngine Engine;
	Durin::Testing::FEngineTestEnvironment EngineEnv(&Engine);
	auto* World = Durin::NewObject<Durin::DWorld>(&Engine, "CloudContractWorld");
	EXPECT_TRUE(World->InitWorld({.Renderer = &Factory}));
	auto* Scene = static_cast<Durin::FScene*>(World->GetRenderScene());
	Engine.SetWorld(World);
	auto* Actor = World->SpawnActor<Durin::AVolumetricCloudActor>("Cloud");
	auto* Component = Actor->GetVolumetricCloudComponent();
	Component->RegisterComponent();
	auto Observation = ObserveClouds(*Scene);
	EXPECT_EQ(Observation.Count, 1u);
	EXPECT_FALSE(Observation.bHasActive);
	Component->SetPriority(50);
	Observation = ObserveClouds(*Scene);
	EXPECT_EQ(Observation.Count, 1u);
	Actor->SetActorHiddenInGame(true);
	EXPECT_EQ(ObserveClouds(*Scene).Count, 1u);
	Component->UnregisterComponent();
	EXPECT_EQ(ObserveClouds(*Scene).Count, 0u);

	Engine.SetWorld(nullptr);
	World->CleanupWorld();
	Durin::FlushRenderingCommands();
	EngineEnv.Reset();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
