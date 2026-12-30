#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "RenderSceneHarness.h"
#include "PreviewSceneHarness.h"
#include "../StaticMesh/DebugTriangle.h"
#include "Widgets/MonaWidgetRoot.h"
#include "EngineTestEnvironment.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectKey.h"
#include "DObject/Package.h"
#include "DynamicRHI.h"
#include "RenderingTest.h"
#include "StaticMesh/StaticMeshTestEnvironment.h"
#include "Widgets/StaticMeshPreview.h"
#include "Engine/World.h"
#include "Engine/Actor.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "GPUScene.h"
#include "RenderResource.h"
#include "Renderers/GPUSceneRendering.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/InstanceSceneDataBuffers.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "RDG/RDG.h"
#include "RDG/RDGDiagnostics.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "Math/Operations.h"
#include "StaticMeshTestAccess.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include "RenderingThread.h"
#include "Components/SplineMeshComponent.h"
#include "Materials/ObjectCacheContext.h"
#include "Physics/BodySetup.h"
#include "Asset/AssetCompilingManager.h"
#include <gtest/gtest.h>

static Durin::Testing::FStaticMeshAssetTestEnvironments Environments;
using FStaticMeshSceneTests = Durin::Testing::FRenderingTest;

TEST_F(FStaticMeshSceneTests, GPUSceneMergesInstanceEditsAndDropsPatchesOnSlotReuse)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	auto* Scene = static_cast<FScene*>(Harness.World->GetRenderScene());
	auto* Actor = Harness.World->SpawnActor<AActor>("InstanceOwner");
	auto* Component = Cast<DInstancedStaticMeshComponent>(
		Actor->AddInstanceComponent(DInstancedStaticMeshComponent::StaticClass(), "Instances"));
	ASSERT_NE(Component, nullptr);
	auto* Mesh = Testing::CreateDebugTriangle();
	Component->SetStaticMesh(Mesh);
	std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 11}, {.Id = 22}}};
	ASSERT_TRUE(Component->SetRenderInstances(Rows));
	FPersistentPrimitiveIndex Slot;
	const auto Publish = [&](uint32 Id, float Payload, int Sign, uint32 ExpectedPacks) {
		Harness.World->SendAllEndOfFrameUpdates();
		EnqueueRenderCommand("CheckInstanceSubmission", [&](FRHICommandListImmediate& Commands) {
			auto& GPU = *Scene->GPUScene;
			const auto Before = GPU.GetStatistics();
			Scene->Update();
			ASSERT_EQ(Scene->GetPrimitiveSceneInfos().size(), 1u);
			const auto* Info = Scene->GetPrimitiveSceneInfos().front();
			if (!Slot.IsValid()) Slot = Info->GetPersistentIndex();
			EXPECT_EQ(GPU.GetPrimitiveSceneInfo(Slot), Info);
			EXPECT_EQ(GPU.GetStatistics().CPUPrimitiveUpdateVisits - Before.CPUPrimitiveUpdateVisits, 1u);
			EXPECT_EQ(GPU.GetStatistics().CPUInstanceTransformPacks - Before.CPUInstanceTransformPacks, ExpectedPacks);
			const auto Offset = GPU.FindInstanceId(Slot, {Id});
			ASSERT_TRUE(Offset.has_value());
			const auto* Source = Info->GetProxy().GetInstanceSceneDataBuffers();
			ASSERT_NE(Source, nullptr);
			const auto Row = *Offset - Info->InstanceSceneDataOffset;
			EXPECT_EQ(Source->GetByRelativeId(Row).CustomData.Values[0], Payload);
			EXPECT_GT(Info->GetInstanceRangeCount(static_cast<int8>(Sign)), 0u);
			FGPUSceneDynamicContext Submission(Scene->GPUScene);
			FRDGBuilder Graph;
			const auto Uniform = GPU.Update(Graph, Submission);
			Graph.Execute(Commands);
			ASSERT_TRUE(Uniform);
			EXPECT_LT(*Offset, Uniform->GPUSceneNumAllocatedInstances);
		});
		FlushRenderingCommands();
	};
	Publish(22, 0.f, 1, 2);
	const auto Mirror = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
	ASSERT_TRUE(Component->SetInstanceTransform(22, Mirror));
	ASSERT_TRUE(Component->SetInstanceCustomData(22, 0, std::array{3.f}));
	Harness.World->SendAllEndOfFrameUpdates();
	ASSERT_TRUE(Component->SetInstanceCustomData(22, 0, std::array{4.f}));
	Publish(22, 4.f, -1, 1);
	ASSERT_TRUE(Component->SetInstanceCustomData(22, 0, std::array{9.f}));
	Publish(22, 9.f, -1, 0);

	// Replacing the list invalidates the pending transform's relative row.
	ASSERT_TRUE(Component->SetInstanceTransform(22, FMatrix(1.0)));
	Harness.World->SendAllEndOfFrameUpdates();
	ASSERT_TRUE(Component->RemoveRenderInstance(22));
	Publish(11, 0.f, 1, 1);

	// Recreate before the next scene update, reusing both the slot and the stable ID.
	ASSERT_TRUE(Component->SetInstanceCustomData(11, 0, std::array{5.f}));
	Harness.World->SendAllEndOfFrameUpdates();
	ASSERT_TRUE(Component->SetInstanceCustomData(11, 0, std::array{6.f}));
	Component->RecreateRenderState();
	Publish(11, 6.f, 1, 1);
	ASSERT_TRUE(Component->SetInstanceCustomData(11, 0, std::array{7.f}));
	Harness.World->SendAllEndOfFrameUpdates();
	Component->UnregisterComponent();
	EnqueueRenderCommand("CollectAfterPrimitiveRemoval", [&](FRHICommandListImmediate& Commands) {
		Scene->Update();
		auto& GPU = *Scene->GPUScene;
		EXPECT_EQ(GPU.GetPrimitiveSceneInfo(Slot), nullptr);
		FDynamicMeshBatch Batch;
		Batch.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
		uint32 Size = 0;
		{
			FGPUSceneDynamicContext Submission(Scene->GPUScene);
			FGPUScenePrimitiveCollector First(Submission, 1);
			FGPUScenePrimitiveCollector Second(Submission, 1);
			// Reservation order fixes the primitive IDs even if the second view writes first.
			const auto B = Second.WriteDynamicPrimitive(Batch);
			Batch.CustomInstanceData.Values[0] = 8.f;
			const auto A = First.WriteDynamicPrimitive(Batch);
			ASSERT_TRUE(A.HasInstanceId() && B.HasInstanceId());
			EXPECT_NE(A.InstanceId, B.InstanceId);
			FRDGBuilder Graph;
			const auto Uniform = GPU.Update(Graph, Submission);
			Graph.Execute(Commands);
			ASSERT_TRUE(Uniform);
			EXPECT_EQ(Uniform->GPUSceneNumAllocatedPrimitives, Slot.Index + 3);
			Size = Uniform->GPUSceneNumAllocatedInstances;
		}
		// Adjacent free spans satisfy a wider request without growing the allocation.
		FGPUSceneDynamicContext Next(Scene->GPUScene);
		FGPUScenePrimitiveCollector Combined(Next, 2);
		const auto Row = Combined.WriteDynamicPrimitive(Batch);
		ASSERT_TRUE(Row.HasInstanceId());
		EXPECT_EQ(Combined.WriteDynamicPrimitive(Batch).InstanceId, Row.InstanceId + 1);
		FRDGBuilder Graph;
		const auto Uniform = GPU.Update(Graph, Next);
		Graph.Execute(Commands);
		ASSERT_TRUE(Uniform);
		EXPECT_EQ(Uniform->GPUSceneNumAllocatedInstances, Size);
	});
	FlushRenderingCommands();
	MarkAsGarbage(Mesh);
}

TEST_F(FStaticMeshSceneTests, GPUSceneUniformUsesCurrentPrimitiveCountWithReusedStorage)
{
	using namespace Durin;
	EnqueueRenderCommand("GPUScenePrimitiveCount", [](FRHICommandListImmediate& Commands) {
		auto Scene = CreateRenderResource<FGPUScene>();
		for (uint32 Count : {2u, 1u, 0u})
		{
			FGPUSceneDynamicContext Submission(Scene);
			FGPUScenePrimitiveCollector Collector(Submission, Count);
			FDynamicMeshBatch Batch;
			Batch.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
			for (uint32 Index = 0; Index < Count; ++Index)
				ASSERT_TRUE(Collector.WriteDynamicPrimitive(Batch).HasInstanceId());

			FRDGBuilder Graph;
			Graph.BeginCapture();
			const auto Uniform = Scene->Update(Graph, Submission);
			Graph.Execute(Commands);
			ASSERT_TRUE(Uniform);
			EXPECT_EQ(Uniform->GPUSceneNumAllocatedPrimitives, Count);
			if (Count == 2)
			{
				const auto Capture = Graph.Capture();
				EXPECT_TRUE(std::ranges::any_of(Capture.Parameters, [](const auto& Parameter) {
					return Parameter.Access == ERHIAccess::TransferWrite && Parameter.bPresent;
				}));
			}
		}
	});
	FlushRenderingCommands();
}

TEST_F(FStaticMeshSceneTests, FindsMeshComponentsAndDeduplicatesEffectiveMaterialUsers)
{
	using namespace Durin;
	Durin::Testing::FRenderSceneHarness Harness;
	auto* Base = NewObject<DMaterial>();
	auto* Other = NewObject<DMaterial>();
	ASSERT_TRUE(Base && Other);
	auto* Mesh = Durin::Testing::CreateDebugTriangle();
	auto* Second = Durin::Testing::CreateDebugTriangle(nullptr, {"Extra"});
	Mesh->SetMaterialSlotDefaultMaterial(0, Base);
	auto* Inherited = Harness.CreateStaticMeshComponent("CacheDefault");
	auto* Overridden = Harness.CreateStaticMeshComponent("CacheOverride");
	auto* Dynamic = Harness.CreateStaticMeshComponent("CacheDynamic");
	auto* Detached = NewObject<DSplineMeshComponent>();
	Inherited->SetStaticMesh(Mesh);
	Overridden->SetStaticMesh(Mesh);
	ASSERT_TRUE(Overridden->SetMaterial(0, Other));
	Dynamic->SetStaticMesh(Second);
	auto* Instance = Dynamic->CreateDynamicMaterialInstance(0, Base);
	ASSERT_NE(Instance, nullptr);
	// Both the dynamic child and its root match the query. Return this primitive once.
	ASSERT_TRUE(Dynamic->SetMaterial(1, Base));
	Detached->SetStaticMesh(Second);

	const auto ExpectMembers = [](const auto& Range, std::vector<DPrimitiveComponent*> Expected) {
		std::vector<DPrimitiveComponent*> Actual;
		for (auto* Component : Range) Actual.push_back(Component);
		EXPECT_TRUE(std::ranges::is_permutation(Actual, Expected));
	};
	{
		FObjectCacheContext Objects;
		ExpectMembers(Objects.GetStaticMeshComponents(Mesh), {Inherited, Overridden});
		ExpectMembers(Objects.GetStaticMeshComponents(Second), {Dynamic, Detached});
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Base), {Inherited, Dynamic});
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Other), {Overridden});
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Instance), {Dynamic});
	}
	MarkAsGarbage(Detached);
	Inherited->SetStaticMesh(Second);
	ASSERT_TRUE(Overridden->SetMaterial(0, nullptr));
	{
		FObjectCacheContext Fresh;
		ExpectMembers(Fresh.GetStaticMeshComponents(Mesh), {Overridden});
		ExpectMembers(Fresh.GetPrimitivesAffectedByMaterial(Base), {Overridden, Dynamic});
		ExpectMembers(Fresh.GetPrimitivesAffectedByMaterial(Other), {});
	}
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Second);
	MarkAsGarbage(Base);
	MarkAsGarbage(Other);
}

TEST_F(FStaticMeshSceneTests, UnhostedWorldAndBoundMaterialCanRetireInOneSweep)
{
	using namespace Durin;
	Durin::Testing::FRenderSceneHarness Harness;
	FRendererModule Renderer;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	auto* Actor = World->SpawnActor<AActor>("RetiringMeshOwner");
	ASSERT_TRUE(Actor);
	auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass(), "Mesh"));
	ASSERT_TRUE(Component);
	Component->SetStaticMesh(Durin::Testing::CreateDebugTriangle());
	auto* Material = NewObject<DMaterial>();
	ASSERT_TRUE(Component->SetMaterial(0, Material));
	Component->RegisterComponent();
	const FObjectKey WorldKey(World), MaterialKey(Material);
	CollectGarbage(EObjectFlags::Standalone);
	Durin::FlushRenderingCommands();
	EXPECT_FALSE(WorldKey.ResolveObjectPtr());
	EXPECT_FALSE(MaterialKey.ResolveObjectPtr());
}

TEST_F(FStaticMeshSceneTests, DefaultMaterialChangesPreserveSplineGeometryAndPendingEdits)
{
	Durin::Testing::FRenderSceneHarness Harness;
	auto* Material = Durin::NewObject<Durin::DMaterial>();
	ASSERT_NE(Material, nullptr);
	auto* Mesh = Durin::Testing::CreateDebugTriangle();
	auto* Owner = Harness.World->SpawnActor<Durin::AActor>("SplineDefaultOwner");
	ASSERT_NE(Owner, nullptr);
	auto* Spline = Durin::Cast<Durin::DSplineMeshComponent>(Owner->AddInstanceComponent(
		Durin::DSplineMeshComponent::StaticClass(), "Spline"));
	ASSERT_NE(Spline, nullptr);
	Spline->SetSplineMeshCollisionMode(Durin::ESplineMeshCollisionMode::DeformedTriangleMesh, false);
	Spline->SetStaticMesh(Mesh);
	const auto State = Spline->GetDerivedState();
	ASSERT_TRUE(State && State->IsValid());
	const auto* Body = Spline->GetBodySetup();
	ASSERT_NE(Body, nullptr);
	const auto Revision = Body->GetRevision();

	Mesh->SetMaterialSlotDefaultMaterial(0, Material);
	EXPECT_EQ(Spline->GetMaterial(0), Material);
	EXPECT_EQ(Spline->GetDerivedState(), State);
	EXPECT_EQ(Body->GetRevision(), Revision);

	auto Params = Spline->GetSplineMeshParams();
	Params.EndPosition.z += 3.0;
	Spline->SetSplineMeshParams(Params, false);
	Mesh->SetMaterialSlotDefaultMaterial(0, nullptr);
	EXPECT_EQ(Spline->GetMaterial(0), nullptr);

	Mesh->SetMaterialSlotDefaultMaterial(0, Material);
	EXPECT_EQ(Spline->GetMaterial(0), Material);
	EXPECT_TRUE(Spline->IsMeshDirty());
	EXPECT_EQ(Spline->GetDerivedState(), State);
	EXPECT_EQ(Body->GetRevision(), Revision);
	Spline->UpdateMesh();
	EXPECT_EQ(Spline->GetDerivedState()->Params, Params);

	ASSERT_TRUE(Spline->SetMaterial(0, Material));
	Mesh->SetMaterialSlotDefaultMaterial(0, nullptr);
	EXPECT_EQ(Spline->GetMaterial(0), Material);

	Spline->UnregisterComponent();
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Material);
}

TEST_F(FStaticMeshSceneTests, PreviewRejectsMissingAndDegenerateGeometryAndRecovers)
{
	using namespace Durin;
	Durin::Testing::FPreviewSceneHarness Harness;
	auto* Mesh = Durin::Testing::CreateDebugTriangle();
	auto* Point = Durin::Testing::CreateDebugTriangle();
	auto* Missing = NewObject<DStaticMesh>();
	ASSERT_TRUE(Mesh && Point && Missing);
	StaticMeshEditor::FStaticMeshPreview Preview(2);
	(void)Preview.Update(*Mesh);
	(void)Preview.Update(*Point);
	FlushRenderingCommands();
	ASSERT_TRUE(Mesh->GetRenderResourceStatus().IsReady());
	ASSERT_TRUE(Point->GetRenderResourceStatus().IsReady());
	auto& Bounds = FStaticMeshTestAccess::GetMutableRenderData(Point)->LODResources.front().LocalBounds;
	const auto Original = Bounds;
	Bounds = FBox(FVector3(0.0), FVector3(0.0));

	const auto Worlds = Harness.GetPreviewWorlds();
	ASSERT_EQ(Worlds.size(), 1u);
	DStaticMeshComponent* Component = nullptr;
	for (const auto& Actor : Worlds.front()->GetActors())
		if (Actor && (Component = Actor->FindComponentByClass<DStaticMeshComponent>())) break;
	ASSERT_TRUE(Component);
	ASSERT_TRUE(Preview.Update(*Mesh).empty());
	EXPECT_EQ(Component->GetStaticMesh(), Mesh);
	Preview.SetWireframe(true);
	EXPECT_EQ(Preview.Update(*Missing), "Render data unavailable");
	EXPECT_FALSE(Component->GetStaticMesh());
	ASSERT_TRUE(Preview.Update(*Mesh).empty());
	EXPECT_EQ(Preview.Update(*Point), "Invalid mesh bounds");
	EXPECT_FALSE(Component->GetStaticMesh());
	Bounds = Original;
	EXPECT_TRUE(Preview.Update(*Point).empty());
	EXPECT_EQ(Component->GetStaticMesh(), Point);
	EXPECT_TRUE(Preview.IsWireframe());
	EXPECT_EQ(Harness.GetPreviewWorlds().size(), 1u);
}

TEST_F(FStaticMeshSceneTests, PreviewTogglesWireframeAndReleasesItsWorld)
{
	Durin::Testing::FPreviewSceneHarness Harness;
	Durin::FObjectKey World;
	Durin::FMonaWidgetRoot Root;
	{
		Durin::StaticMeshEditor::FStaticMeshPreview Preview(1);
		const auto Worlds = Harness.GetPreviewWorlds();
		ASSERT_EQ(Worlds.size(), 1u);
		World = Durin::FObjectKey(Worlds.front());
		using namespace Durin;
		ASSERT_TRUE(Root.SetSurface({640, 480}, 1));
		const auto Viewport = Preview.GetViewportWidget();
		ASSERT_TRUE(Viewport);
		ASSERT_TRUE(Root.SetContent(Viewport));
		Root.Update();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {20, 30}}));
		EXPECT_EQ(Root.GetCapture(), Viewport);
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {40, 50}}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {40, 50}}));
		EXPECT_FALSE(Root.GetCapture());
		ASSERT_TRUE(Root.Dispatch({EMonaInput::MiddleDown, {20, 30}}));
		EXPECT_EQ(Root.GetCapture(), Viewport);
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {60, 70}}));
		Root.LoseCapture();
		EXPECT_FALSE(Root.GetCapture());
		EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Wheel, .Position = {20, 30}, .WheelDelta = 1}));
		EXPECT_EQ(Root.GetFocus(), Viewport);
		EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::F}));
		EXPECT_FALSE(Preview.IsWireframe());
		Preview.SetWireframe(true);
		EXPECT_TRUE(Preview.IsWireframe());
		Preview.SetVisible(false);
		Preview.ResetView();
		// Leave the surface mounted across teardown, as for deferred window destruction.
	}
	EXPECT_FALSE(Root.Dispatch({.Type = Durin::EMonaInput::Wheel, .Position = {20, 30}, .WheelDelta = 1}));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(World.ResolveObjectPtr(), nullptr);
}
