#include "NativeAssetEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

#include "RenderingTest.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/LightSceneProxy.h"
#include "Actors/DirectionalLightActor.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "LightSceneTestSupport.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Math/Operations.h"
#include "RenderingThread.h"
#include "SceneInfo.h"
#include "LightSceneInfo.h"
#include "RendererModule.h"
#include "SceneTestAccess.h"
#include "RHICommandList.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
#else
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment> Environments;
#endif
}

using FRendererSceneTests = Durin::Testing::FRenderingTest;

namespace
{
	auto ObserveDirectionalIntensity(Durin::FScene& Scene) -> std::optional<float>
	{
		std::optional<float> Intensity;
		Durin::EnqueueRenderCommand("ObserveDirectionalLight", [&](Durin::FRHICommandListImmediate&) {
			for (const auto* Light : Scene.GetLightSceneInfos())
				if (Light->GetKind() == Durin::ELightSceneProxyKind::Directional)
					Intensity = Light->GetDirectionalProxy().GetData().Intensity;
		});
		Durin::FlushRenderingCommands();
		return Intensity;
	}

	// Scene release and proxy destruction are queued. Both must finish before
	// the borrowed mesh data goes out of scope, including on assertion failure.
	struct FMeshTestScene
	{
		Durin::FStaticMeshRenderData RenderData;
		Durin::FSceneTestOwner Owner;

		~FMeshTestScene()
		{
			Owner.Reset();
			Durin::FlushRenderingCommands();
		}
	};
}

TEST_F(FRendererSceneTests, WorldCleanupRetiresProxiesAfterQueuedMutations)
{
	Durin::FRendererModule RendererModule;
	auto Standalone = RendererModule.CreateScene();
	EXPECT_EQ(Standalone->GetWorld(), nullptr);
	auto* World = Durin::NewObject<Durin::DWorld>();
	ASSERT_TRUE(World->InitWorld({.Renderer = &RendererModule}));
	auto* ConcreteScene = static_cast<Durin::FScene*>(World->GetRenderScene());
	EXPECT_EQ(ConcreteScene->GetWorld(), World);
	Durin::FSceneInterfaceTestAccess::ReleaseScene(Standalone);

	struct FTrackedProxy final : Durin::FStaticMeshSceneProxy
	{
		FTrackedProxy(const Durin::FStaticMeshRenderData& Data, bool& Retired)
			: FStaticMeshSceneProxy(&Data, {}), bRetired(Retired) {}
		~FTrackedProxy() override { bRetired = Durin::IsInRenderingThread(); }
		bool& bRetired;
	};

	Durin::FStaticMeshRenderData RenderData;
	bool bRetired = false;
	Durin::FSceneInterfaceTestAccess::AddPrimitiveProxy(*ConcreteScene, Durin::FPrimitiveComponentId(1),
		std::make_unique<FTrackedProxy>(RenderData, bRetired), Durin::FMatrix(1.0));
	Durin::EnqueueRenderCommand("ObserveQueuedSceneMutation", [ConcreteScene](Durin::FRHICommandListImmediate&) {
		ConcreteScene->UpdateAllPrimitiveSceneInfos();
		EXPECT_EQ(ConcreteScene->GetPrimitiveSceneInfos().size(), 1u);
	});
	World->CleanupWorld();
	EXPECT_EQ(World->GetRenderScene(), nullptr);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(bRetired);
}

TEST_F(FRendererSceneTests, SceneReleaseRejectsMutationAndSecondRelease)
{
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene->Release();
		Scene->UpdatePrimitiveVisibility(Durin::FPrimitiveComponentId(1), true); }, "");
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene->Release();
		Scene->Release(); }, "");
}

TEST_F(FRendererSceneTests, SceneOwnerRequiresExplicitRelease)
{
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene.reset(); }, "");
}

TEST_F(FRendererSceneTests, RendererShutdownRejectsAnActiveScene)
{
	Durin::FRendererModule Renderer;
	auto Scene = Renderer.CreateScene();
	EXPECT_DEATH_IF_SUPPORTED(Renderer.ShutdownModule(), "");
	Durin::FSceneInterfaceTestAccess::ReleaseScene(Scene);
}

TEST_F(FRendererSceneTests, DetachReleasesRepeatedSlotsBeforeFirstSceneUpdate)
{
	using namespace Durin;
	auto Other = FMaterialRenderProxy::Create();
	auto Retiring = FMaterialRenderProxy::Create();
	FSceneTestOwner Scene;
	const FPrimitiveComponentId Id{9103};
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, Id,
		std::make_unique<FStaticMeshSceneProxy>(nullptr, std::vector{Retiring.get(), Other.get(), Retiring.get()}), FMatrix(1.0));
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, Id);
	Retiring.reset();
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
	EXPECT_TRUE(Scene->GetPrimitiveSceneInfos().empty());
}

TEST_F(FRendererSceneTests, PrimitiveUpdatesPreserveBoundsAndVisibility)
{
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-1.0, -2.0, -3.0),
		Durin::FVector3(1.0, 2.0, 3.0)
	);
	const Durin::FPrimitiveComponentId Id(41);
	const Durin::FMatrix InitialTransform = Durin::Math::TranslationMatrix(
		Durin::FVector3(10.0, 20.0, 30.0)
	);

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxy*>{}), InitialTransform);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	const Durin::FPrimitiveSceneInfo* Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetId(), Id);
	EXPECT_TRUE(Info->GetLocalBounds().bIsValid);
	EXPECT_EQ(Info->GetWorldBounds().Min, Durin::FVector3(9.0, 18.0, 27.0));
	EXPECT_EQ(Info->GetWorldBounds().Max, Durin::FVector3(11.0, 22.0, 33.0));
	Scene.UpdatePrimitiveVisibility(Id, false);
	Durin::FlushRenderingCommands();
	EXPECT_FALSE(Info->IsVisible());
	Scene.UpdatePrimitiveVisibility(Id, true);
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(Info->IsVisible());
	Scene.UpdatePrimitiveTransform(
		Id,
		Durin::Math::ScaleMatrix(Durin::FVector3(-2.0, 3.0, 0.5))
	);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_EQ(Info->GetWorldBounds().Min, Durin::FVector3(-2.0, -6.0, -1.5));
	EXPECT_EQ(Info->GetWorldBounds().Max, Durin::FVector3(2.0, 6.0, 1.5));

	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
	Scene.UpdatePrimitiveTransform(Id, Durin::FMatrix(2.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_TRUE(Scene.GetPrimitiveSceneInfos().empty());

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxy*>{}), Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
}

TEST_F(FRendererSceneTests, InstanceEditsFollowStableIdsAcrossReorderAndReplacement)
{
	using namespace Durin;
	FMeshTestScene Mesh;
	Mesh.RenderData.LocalBounds = FBox(FVector3(-1.0), FVector3(1.0));
	auto& Scene = *Mesh.Owner;
	const FPrimitiveComponentId Id{41};
	const auto Translate = [](double X) { return Math::TranslationMatrix(FVector3(X, 0.0, 0.0)); };
	std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 90}, {.Id = 3}}};
	FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, Id,
		std::make_unique<FInstancedStaticMeshSceneProxy>(&Mesh.RenderData, std::vector<FMaterialRenderProxy*>{},
			FStaticMeshRenderInstances::TryCreate(Rows).value()), FMatrix(1.0));
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	std::ranges::reverse(Rows);
	Scene.UpdatePrimitiveInstances(Id, FStaticMeshRenderInstances::TryCreate(Rows).value());
	FPrimitiveCustomData Tint;
	Tint.Values[5] = 2.f;
	Scene.UpdatePrimitiveInstances(Id, FInstanceDataDelta{
		.Transforms = {{{90}, Translate(8.0)}}, .CustomData = {{{3}, Tint}}});
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	const auto& Info = *Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info.GetLocalBounds().Max.x, 9.0);
	const auto* Source = Info.GetProxy().GetInstanceSceneDataBuffers();
	ASSERT_TRUE(Source);
	const auto& Instances = Source->GetInstances();
	ASSERT_EQ(Instances.size(), 2u);
	EXPECT_EQ(Instances[0].Id.Id, 3u);
	EXPECT_EQ(Instances[0].CustomData.Values[5], 2.f);
	EXPECT_EQ(Instances[1].LocalToPrimitive, Translate(8.0));

	Scene.UpdatePrimitiveInstances(Id, FStaticMeshRenderInstances{});
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	EXPECT_FALSE(Scene.GetPrimitiveSceneInfos().front()->GetLocalBounds().bIsValid);
	Scene.UpdatePrimitiveInstances(Id, FStaticMeshRenderInstances::TryCreate(Rows).value());
	Scene.UpdatePrimitiveInstances(Id, FInstanceDataDelta{.Transforms = {{{999}, Translate(20.0)}}});
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetLocalBounds().Max.x, 1.0);
}

TEST_F(FRendererSceneTests, ReplacingPrimitiveWithSameIdInvalidatesEarlierReference)
{
	using namespace Durin;
	FMeshTestScene Mesh;
	auto& Scene = *Mesh.Owner;
	const FPrimitiveComponentId Id{9};
	const auto Replace = [&] {
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id,
			std::make_unique<FStaticMeshSceneProxy>(&Mesh.RenderData, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0));
		FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	};
	Replace();
	FPrimitiveSceneInfoRef Previous;
	EnqueueRenderCommand("BorrowPrimitive", [&](FRHICommandListImmediate&) {
		ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
		Previous = Scene.GetPrimitiveSceneInfos().front()->GetSceneInfoRef();
		ASSERT_TRUE(Previous.Resolve());
	});
	FlushRenderingCommands();
	Replace();
	EnqueueRenderCommand("CheckReplacedPrimitive", [&](FRHICommandListImmediate&) {
		EXPECT_FALSE(Previous.Resolve());
		ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
		EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetId(), Id);
	});
	FlushRenderingCommands();
}

TEST_F(FRendererSceneTests, DirectionalLightProxyOutlivesPublisherAndUsesFifoRetirement)
{
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	EXPECT_EQ(PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::InvalidLightComponentId, Durin::FDirectionalLightSceneData{}), nullptr);
	const Durin::FLightComponentId Id(7);
	Durin::FLightSceneProxy* FirstToken = nullptr;
	{
		Durin::FDirectionalLightSceneData Data;
		Data.Intensity = 2.0f;
		FirstToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
			Scene, Id, Data
		);
	}
	Durin::FlushRenderingCommands();
	EXPECT_EQ(ObserveDirectionalIntensity(Scene), 2.0f);

	Durin::FDirectionalLightSceneData Replacement;
	Replacement.Intensity = 5.0f;
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, FirstToken);
	auto* ReplacementToken =
		PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
			Scene, Id, Replacement
		);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, ReplacementToken);
	Durin::FlushRenderingCommands();
	EXPECT_FALSE(ObserveDirectionalIntensity(Scene));

	PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Id, Replacement
	);
	Durin::FlushRenderingCommands();
	EXPECT_EQ(ObserveDirectionalIntensity(Scene), 5.0f);
}

TEST(FStoppedRenderQueueTests, ComponentPublicationRequiresCommandAdmission)
{
	Durin::Testing::FScopedRHIEnvironment Device(Durin::ERHIInitializationMode::Headless);
	ASSERT_FALSE(Durin::IsRenderingThreadRunning());
	EXPECT_DEATH_IF_SUPPORTED({
		Durin::FRendererModule Factory;
		auto* World = Durin::NewObject<Durin::DWorld>();
		EXPECT_TRUE(World->InitWorld({.Renderer = &Factory}));
		auto* Level = World->GetPersistentLevel();
		Level->SpawnActor<Durin::ADirectionalLightActor>("RejectedScenePublicationLight"); }, "");
}

TEST_F(FRendererSceneTests, LightRemovalPreservesReplacementWithReusedId)
{
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	Durin::FPointLightSceneData Point;
	Point.Intensity = 1.0f;
	auto* PointToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(77), Point
	);
	Durin::FSpotLightSceneData Spot;
	Spot.Intensity = 1.0f;
	auto* Surviving = PublishLightForTest<Durin::FPointLightSceneProxy>(Scene, Durin::FLightComponentId(9001), Point);
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetLightSceneInfos().size(), 2u);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, PointToken);
	PublishLightForTest<Durin::FSpotLightSceneProxy>(Scene, Durin::FLightComponentId(77), Spot);
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetLightSceneInfos().size(), 2u);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, Surviving);
	Durin::FlushRenderingCommands();
	const auto& Lights = Scene.GetLightSceneInfos();
	ASSERT_EQ(Lights.size(), 1u);
	EXPECT_EQ(Lights.front()->GetKind(), Durin::ELightSceneProxyKind::Spot);
	EXPECT_EQ(Lights.front()->GetId().Value, 77u);
}

TEST_F(FRendererSceneTests, SplineUpdatesKeepDeformationAndBoundsConsistent)
{
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	Durin::FSplineMeshRenderDynamicData First{
		.Params = {},
		.LocalBounds = Durin::FBox({0.0, -1.0, -1.0}, {10.0, 1.0, 1.0})
	};
	const Durin::FPrimitiveComponentId Id(92);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FSplineMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxy*>{}, First), Durin::Math::TranslationMatrix(Durin::FVector3(2.0, 0.0, 0.0)));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	const Durin::FPrimitiveSceneInfo* Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	EXPECT_EQ(Info->GetWorldBounds().Min.x, 2.0);

	auto Second = First;
	Second.Params.EndPosition = {20.0, 10.0, 0.0};
	Second.LocalBounds = Durin::FBox({-2.0, -3.0, -1.0}, {23.0, 13.0, 1.0});
	Scene.UpdateSplineMeshDynamicData(Id, Second);
	Durin::FlushRenderingCommands();
	Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, Second.Params);
	EXPECT_EQ(Info->GetLocalBounds().Min.x, -2.0);
	EXPECT_EQ(Info->GetWorldBounds().Min.x, 0.0);
	auto Invalid = Second;
	Invalid.LocalBounds = {};
	Scene.UpdateSplineMeshDynamicData(Id, Invalid);
	Invalid = First;
	Invalid.Params.EndScale.x = std::numeric_limits<double>::quiet_NaN();
	Scene.UpdateSplineMeshDynamicData(Id, Invalid);
	Durin::FlushRenderingCommands();
	Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, Second.Params);
	EXPECT_EQ(Info->GetLocalBounds().Min.x, -2.0);

	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
	Scene.UpdateSplineMeshDynamicData(Id, Second); // No membership; cannot affect the replacement.
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FSplineMeshSceneProxy>(&RenderData,
		std::vector<Durin::FMaterialRenderProxy*>{}, First), Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	Scene.UpdateSplineMeshDynamicData(Id, Second);
	Scene.UpdateSplineMeshDynamicData(Id, First); // Later submission wins even when its values repeat.
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
}
