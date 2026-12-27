#include "Widgets/MonaWidgetRoot.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "EngineTestEnvironment.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectKey.h"
#include "DObject/Package.h"
#include "MaterialTestSupport.h"
#include "DynamicRHI.h"
#include "RenderingTest.h"
#include "StaticMesh/StaticMeshTestEnvironment.h"
#include "Widgets/StaticMeshPreview.h"
#include "Engine/World.h"
#include "Engine/Actor.h"
#include "Components/StaticMeshComponent.h"
#include "StaticMeshTestAccess.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include "RenderingThread.h"
#include "Components/SplineMeshComponent.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialRenderProxy.h"
#include "Physics/BodySetup.h"
#include "StaticMesh/StaticMeshRenderStateRecreateContext.h"
#include "Asset/AssetCompilingManager.h"

static Durin::Testing::FStaticMeshAssetTestEnvironments Environments;
using FStaticMeshSceneTests = Durin::Testing::FRenderingTest;

namespace
{
	auto MakeExpandedMaterial(const char* Name) -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)) return nullptr;
		if (!FinishMaterialCompileForTest(*Material)) return nullptr;
		return Material;
	}

	auto RecreateStaticMeshState(Durin::DStaticMesh* Mesh) -> void
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(Mesh);
	}

	auto SetDefaultMaterial(
		Durin::DStaticMesh* Mesh,
		uint64 SlotIndex,
		Durin::DMaterialInterface* Material
	) -> void
	{
		auto* Slots = static_cast<Durin::FArrayProperty*>(Mesh->GetClass()->FindPropertyByName("MaterialSlots"));
		ASSERT_NE(Slots, nullptr);
		auto* Slot = static_cast<Durin::FMeshMaterialSlotDefinition*>(Slots->GetMutableElementPtr(Mesh, SlotIndex));
		ASSERT_NE(Slot, nullptr);
		Slot->DefaultMaterial = Material;
	}

	struct FPrimitiveSnapshot
	{
		size_t Count = 0;
		const Durin::FMaterialRenderProxy* FirstMaterial = nullptr;
	};

	auto CapturePrimitives(Durin::FScene* Scene) -> FPrimitiveSnapshot
	{
		Scene->GetWorld()->SendAllEndOfFrameUpdates();
		FPrimitiveSnapshot Snapshot;
		Durin::EnqueueRenderCommand("CapturePrimitives",
			[Scene, &Snapshot](Durin::FRHICommandListImmediate&) {
				Scene->UpdateAllPrimitiveSceneInfos();
				Snapshot.Count = Scene->GetPrimitiveSceneInfos().size();
				if (Snapshot.Count == 1)
				{
					const auto Materials = Scene->GetPrimitiveSceneInfos().front()->GetProxy().GetUsedMaterials();
					if (!Materials.empty()) Snapshot.FirstMaterial = Materials.front();
				}
			});
		WaitForRenderingThread();
		return Snapshot;
	}
}

TEST_F(FStaticMeshSceneTests, FindsMeshComponentsAndDeduplicatesEffectiveMaterialUsers)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Base = MakeExpandedMaterial("CacheBase");
	auto* Other = MakeExpandedMaterial("CacheOther");
	ASSERT_TRUE(Base && Other);
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	auto* Second = DStaticMesh::CreateDebugTriangle();
	Mesh->SetMaterialSlotDefaultMaterial(0, Base);
	AddDebugMaterialSlot(Second, "Extra");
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
		const auto First = Objects.GetStaticMeshComponents(Mesh);
		ExpectMembers(Objects.GetStaticMeshComponents(Second), {Dynamic, Detached});
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Base), {Inherited, Dynamic});
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Other), {Overridden});
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Instance), {Dynamic});
		ExpectMembers(First, {Inherited, Overridden});
		const auto Captured = Objects.GetStaticMeshComponents(Second);
		Objects.EndDiscovery();
		MarkAsGarbage(Detached);
		ExpectMembers(Captured, {Dynamic});
	}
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

TEST_F(FStaticMeshSceneTests, UsesRetainedWorldSceneWithoutGlobalEngine)
{
	FRenderSceneHarness Harness;
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("RecreateWithoutGlobalEngine");
	Component->SetStaticMesh(Mesh);
	ASSERT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);

	Durin::Testing::FEngineTestEnvironment NoEngine(nullptr);
	const auto RecreateStart = std::chrono::steady_clock::now();
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(Mesh);
		EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 0u);
	}
	EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);
	const auto RecreateMicroseconds =
		std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - RecreateStart)
			.count();
	std::cout
		<< "[StaticMeshRenderStateMetric] detach_recreate_us="
		<< RecreateMicroseconds
		<< " proxies_before=1 proxies_during=0 proxies_after=1\n";
	NoEngine.Reset();

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
}

TEST_F(FStaticMeshSceneTests, SkipsUnregisteredReassignedAndGarbageComponents)
{
	FRenderSceneHarness Harness;
	auto* FirstMesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* SecondMesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Registered = Harness.CreateStaticMeshComponent("RecreateRegistered");
	Registered->SetStaticMesh(FirstMesh);
	auto* Unregistered = Durin::NewObject<Durin::DStaticMeshComponent>();
	Unregistered->SetStaticMesh(FirstMesh);
	ASSERT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);

	const Durin::FStaticMeshSceneProxy* Reassigned = nullptr;
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(FirstMesh);
		EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 0u);
		Registered->SetStaticMesh(SecondMesh);
		Reassigned = CaptureMaterialSlots(Harness.Scene).Proxy;
		ASSERT_NE(Reassigned, nullptr);
		Durin::MarkAsGarbage(Unregistered);
	}
	EXPECT_EQ(CaptureMaterialSlots(Harness.Scene).Proxy, Reassigned);

	Registered->UnregisterComponent();
	Durin::MarkAsGarbage(Registered);
	Durin::MarkAsGarbage(SecondMesh);
	Durin::MarkAsGarbage(FirstMesh);
}

TEST_F(FStaticMeshSceneTests, RejectsReusedObjectSlotGeneration)
{
	FRenderSceneHarness Harness;
	auto* Owner = Harness.World->SpawnActor<Durin::AActor>("ReplacementOwner");
	ASSERT_NE(Owner, nullptr);
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Durin::AddToRoot(Mesh);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	auto* Previous = Durin::NewObject<Durin::DStaticMeshComponent>();
	Previous->SetStaticMesh(Mesh);
	Previous->RegisterComponent();
	const Durin::FObjectKey OldKey(Previous);
	const Durin::FStaticMeshSceneProxy* BeforeRestore = nullptr;
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(Mesh);
		Durin::MarkAsGarbage(Previous);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		auto* Replacement = Durin::Cast<Durin::DStaticMeshComponent>(Owner->AddInstanceComponent(
			Durin::DStaticMeshComponent::StaticClass(), "Replacement"));
		ASSERT_NE(Replacement, nullptr);
		EXPECT_EQ(OldKey.ResolveObjectPtr(), nullptr);
		EXPECT_NE(Durin::FObjectKey(Replacement), OldKey);
		Replacement->SetStaticMesh(Mesh);
		BeforeRestore = CaptureMaterialSlots(Harness.Scene).Proxy;
		ASSERT_NE(BeforeRestore, nullptr);
	}
	EXPECT_EQ(CaptureMaterialSlots(Harness.Scene).Proxy, BeforeRestore);

	Durin::RemoveFromRoot(Mesh);
	Durin::MarkAsGarbage(Mesh);
}

TEST_F(FStaticMeshSceneTests, CollectionDetachesDeferredAndEliminatedBindingsBeforeMaterialRelease)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	auto* Base = NewObject<DMaterial>();
	SetDefaultMaterial(Mesh, 0, Base);
	auto* Component = Harness.CreateStaticMeshComponent("CollectBindings");
	Component->SetStaticMesh(Mesh);
	auto* First = NewObject<DMaterial>();
	ASSERT_TRUE(Component->SetMaterial(0, First));
	Component->RegisterComponent();
	ASSERT_EQ(CapturePrimitives(Harness.Scene).FirstMaterial, First->GetRenderProxy(Harness.Scene->GetFeatureLevel()));

	// Neither a view submission nor an explicit end-of-frame update intervenes.
	auto* Second = NewObject<DMaterial>();
	ASSERT_TRUE(Component->SetMaterial(0, Second));
	const FObjectKey OldMaterial(First);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(OldMaterial.ResolveObjectPtr());
	EXPECT_FALSE(Component->HasSceneProxy());
	ASSERT_EQ(CapturePrimitives(Harness.Scene).FirstMaterial, Second->GetRenderProxy(Harness.Scene->GetFeatureLevel()));

	MarkAsGarbage(Second);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Component->HasMaterialOverride(0));
	EXPECT_FALSE(Component->HasSceneProxy());
	ASSERT_EQ(CapturePrimitives(Harness.Scene).FirstMaterial, Base->GetRenderProxy(Harness.Scene->GetFeatureLevel()));

	MarkAsGarbage(Base);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Component->HasSceneProxy());
	EXPECT_FALSE(Component->GetMaterial(0));
	EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);
	Component->UnregisterComponent();
}

TEST_F(FStaticMeshSceneTests, UnhostedWorldAndBoundMaterialCanRetireInOneSweep)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	FRendererModule Renderer;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	auto* Actor = World->SpawnActor<AActor>("RetiringMeshOwner");
	ASSERT_TRUE(Actor);
	auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass(), "Mesh"));
	ASSERT_TRUE(Component);
	Component->SetStaticMesh(DStaticMesh::CreateDebugTriangle());
	auto* Material = NewObject<DMaterial>();
	ASSERT_TRUE(Component->SetMaterial(0, Material));
	Component->RegisterComponent();
	ASSERT_TRUE(Component->HasSceneProxy());
	const FObjectKey WorldKey(World), MaterialKey(Material);
	CollectGarbage(EObjectFlags::Standalone);
	WaitForRenderingThread();
	EXPECT_FALSE(WorldKey.ResolveObjectPtr());
	EXPECT_FALSE(MaterialKey.ResolveObjectPtr());
}

TEST_F(FStaticMeshSceneTests, NamedMaterialReconstructionDetachesBeforeReusingItsAddress)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	auto* Material = NewObject<DMaterial>(GetTransientPackage(), "ReconstructedSlot");
	SetDefaultMaterial(Mesh, 0, Material);
	auto* Inherited = Harness.CreateStaticMeshComponent("InheritedBinding");
	Inherited->SetStaticMesh(Mesh);
	Inherited->RegisterComponent();
	auto* Overridden = Harness.CreateStaticMeshComponent("OverriddenBinding");
	Overridden->SetStaticMesh(Mesh);
	ASSERT_TRUE(Overridden->SetMaterial(0, NewObject<DMaterial>()));
	Overridden->RegisterComponent();
	ASSERT_EQ(CapturePrimitives(Harness.Scene).Count, 2u);

	// A live-only cache would lose the old binding before its address is reused.
	MarkAsGarbage(Material);
	auto* Replacement = NewObject<DMaterial>(GetTransientPackage(), "ReconstructedSlot");
	ASSERT_EQ(Replacement, Material);
	EXPECT_FALSE(Inherited->HasSceneProxy());
	EXPECT_TRUE(Overridden->HasSceneProxy());
	const auto Rebuilt = CaptureMaterialSlots(Harness.Scene, Inherited->GetPrimitiveComponentId());
	ASSERT_EQ(Rebuilt.MaterialProxies.size(), 1u);
	EXPECT_EQ(Rebuilt.MaterialProxies.front(), Replacement->GetRenderProxy(Harness.Scene->GetFeatureLevel()));
	Overridden->UnregisterComponent();
	Inherited->UnregisterComponent();
}

TEST_F(FStaticMeshSceneTests, MeshDestructionWaitsForQueuedPrimitiveRemoval)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	ASSERT_TRUE(GDynamicRHI);
	auto* Component = Harness.CreateStaticMeshComponent("RetiringMesh");
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	const FObjectKey Key(Mesh);
	Component->SetStaticMesh(Mesh);
	Component->RegisterComponent();
	ASSERT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);

	ASSERT_GT(Mesh->GetRenderData()->GetNumInitializedResources(), 0u);
	std::atomic<bool> Resume = false;
	EnqueueRenderCommand("HoldMeshRemoval", [&](FRHICommandListImmediate&) { Resume.wait(false); });
	MarkAsGarbage(Mesh);
	CollectGarbage(EObjectFlags::Standalone, false);
	Durin::FinalizeIncrementalReachabilityAnalysis();
	Durin::UnhashUnreachableObjects(false);
	EXPECT_FALSE(Component->HasSceneProxy());
	if (GDObjectArray.Resolve(Key) == Mesh) EXPECT_FALSE(Mesh->IsReadyForFinishDestroy());
	else ADD_FAILURE() << "Mesh storage was freed before primitive removal.";
	Resume.store(true);
	Resume.notify_all();
	IncrementalPurgeGarbage(false);
	WaitForRenderingThread();
	EXPECT_FALSE(GDObjectArray.Resolve(Key));
	Component->UnregisterComponent();
}

TEST_F(FStaticMeshSceneTests, NamedMeshReconstructionDetachesItsUsersBeforeReleasingGeometry)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("ReconstructedMeshBinding");
	Component->SetStaticMesh(Mesh);
	Component->RegisterComponent();
	ASSERT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);
	auto* Replacement = NewObject<DStaticMesh>(Mesh->GetOuter(), Mesh->GetFName());
	ASSERT_EQ(Replacement, Mesh);
	EXPECT_FALSE(Component->HasSceneProxy());
	EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 0u);
	Component->UnregisterComponent();
}

TEST_F(FStaticMeshSceneTests, CurrentAssignmentsAndDefaultsDriveLoadedComponentScans)
{
	FRenderSceneHarness Harness;
	auto* First = MakeExpandedMaterial("StaticMeshScanFirst");
	auto* Second = MakeExpandedMaterial("StaticMeshScanSecond");
	First->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.2, 0.3, 0.4));
	Second->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.7, 0.6, 0.5));
	(void)Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	auto* FirstMesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* SecondMesh = Durin::DStaticMesh::CreateDebugTriangle();
	SetDefaultMaterial(FirstMesh, 0, First);
	SetDefaultMaterial(SecondMesh, 0, Second);

	auto* Component = Harness.CreateStaticMeshComponent("StaticMeshScanComponent");
	Component->SetStaticMesh(FirstMesh);
	Component->RegisterComponent();
	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Initial.MaterialProxies.size(), 1);
	EXPECT_EQ(Initial.MaterialProxies[0], First->GetRenderProxy(Harness.Scene->GetFeatureLevel()));

	RecreateStaticMeshState(SecondMesh);
	const FMaterialSlotsSnapshot UnrelatedUpdate = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(UnrelatedUpdate.Proxy, Initial.Proxy);

	FirstMesh->SetMaterialSlotDefaultMaterial(0, Second);
	const FMaterialSlotsSnapshot DefaultUpdate = CaptureMaterialSlots(Harness.Scene);

	ASSERT_EQ(DefaultUpdate.MaterialProxies.size(), 1u);
	EXPECT_EQ(DefaultUpdate.MaterialProxies[0], Second->GetRenderProxy(Harness.Scene->GetFeatureLevel()));

	Component->SetStaticMesh(SecondMesh);
	const FMaterialSlotsSnapshot Reassigned = CaptureMaterialSlots(Harness.Scene);
	EXPECT_NE(Reassigned.RenderData, DefaultUpdate.RenderData);
	RecreateStaticMeshState(FirstMesh);
	const FMaterialSlotsSnapshot PreviousMeshUpdate = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(PreviousMeshUpdate.Proxy, Reassigned.Proxy);
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(SecondMesh);
		EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 0u);
	}
	const FMaterialSlotsSnapshot CurrentMeshUpdate = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);
	EXPECT_EQ(CurrentMeshUpdate.RenderData, SecondMesh->GetRenderData());

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(SecondMesh);
	Durin::MarkAsGarbage(FirstMesh);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
}

TEST_F(FStaticMeshSceneTests, DefaultMaterialChangesPreserveSplineGeometryAndPendingEdits)
{
	FRenderSceneHarness Harness;
	auto* Material = MakeExpandedMaterial("SplineSlotDefault");
	ASSERT_NE(Material, nullptr);
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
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
	const auto Initial = CapturePrimitives(Harness.Scene);
	ASSERT_EQ(Initial.Count, 1u);

	Mesh->SetMaterialSlotDefaultMaterial(0, Material);
	const auto Bound = CapturePrimitives(Harness.Scene);
	EXPECT_EQ(Bound.FirstMaterial, Material->GetRenderProxy(Harness.Scene->GetFeatureLevel(),
		Harness.Scene->GetMaterialQuality()));
	EXPECT_EQ(Spline->GetDerivedState(), State);
	EXPECT_EQ(Body->GetRevision(), Revision);

	auto Params = Spline->GetSplineMeshParams();
	Params.EndPosition.z += 3.0;
	Spline->SetSplineMeshParams(Params, false);
	Mesh->SetMaterialSlotDefaultMaterial(0, nullptr);
	const auto Cleared = CapturePrimitives(Harness.Scene);
	EXPECT_EQ(Cleared.Count, 1u);
	EXPECT_EQ(Cleared.FirstMaterial, Initial.FirstMaterial);

	// Exercise the missing-proxy path used when PSO publication was delayed.
	Spline->DestroyRenderState();
	Mesh->SetMaterialSlotDefaultMaterial(0, Material);
	const auto Restored = CapturePrimitives(Harness.Scene);
	ASSERT_EQ(Restored.Count, 1u);
	EXPECT_EQ(Restored.FirstMaterial, Bound.FirstMaterial);
	EXPECT_TRUE(Spline->IsMeshDirty());
	EXPECT_EQ(Spline->GetDerivedState(), State);
	EXPECT_EQ(Body->GetRevision(), Revision);
	Spline->UpdateMesh();
	EXPECT_EQ(Spline->GetDerivedState()->Params, Params);

	ASSERT_TRUE(Spline->SetMaterial(0, Material));
	const auto Overridden = CapturePrimitives(Harness.Scene);
	Mesh->SetMaterialSlotDefaultMaterial(0, nullptr);
	EXPECT_EQ(CapturePrimitives(Harness.Scene).FirstMaterial, Overridden.FirstMaterial);

	Spline->UnregisterComponent();
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Material);
}

TEST_F(FStaticMeshSceneTests, LoadedComponentScanSkipsGarbageObjects)
{
	FRenderSceneHarness Harness;
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("GarbageStaticMeshScanComponent");
	Component->SetStaticMesh(Mesh);
	Component->RegisterComponent();
	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);

	Durin::MarkAsGarbage(Component);
	RecreateStaticMeshState(Mesh);
	const FMaterialSlotsSnapshot AfterUpdate = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(AfterUpdate.Proxy, Initial.Proxy);

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Mesh);
}

TEST_F(FStaticMeshSceneTests, LaterScansResolveReusedObjectSlotsByGenerationAndCurrentMesh)
{
	FRenderSceneHarness Harness;
	auto* FirstMesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* SecondMesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Previous = Durin::NewObject<Durin::DStaticMeshComponent>();
	Previous->SetStaticMesh(FirstMesh);
	const Durin::FObjectKey PreviousHandle = Durin::FObjectKey(Previous);

	Durin::AddToRoot(FirstMesh);
	Durin::AddToRoot(SecondMesh);
	Durin::MarkAsGarbage(Previous);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(PreviousHandle.ResolveObjectPtr(), nullptr);

	auto* Replacement = Harness.CreateStaticMeshComponent("ReplacementStaticMeshScanComponent");
	const Durin::FObjectKey ReplacementHandle = Durin::FObjectKey(Replacement);
	EXPECT_TRUE(ReplacementHandle != PreviousHandle);
	Replacement->SetStaticMesh(SecondMesh);
	Replacement->RegisterComponent();
	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);

	RecreateStaticMeshState(FirstMesh);
	const FMaterialSlotsSnapshot PreviousMeshUpdate = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(PreviousMeshUpdate.Proxy, Initial.Proxy);
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(SecondMesh);
		EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 0u);
	}
	const FMaterialSlotsSnapshot CurrentMeshUpdate = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);
	EXPECT_EQ(CurrentMeshUpdate.RenderData, SecondMesh->GetRenderData());

	Replacement->UnregisterComponent();
	Durin::RemoveFromRoot(SecondMesh);
	Durin::RemoveFromRoot(FirstMesh);
	Durin::MarkAsGarbage(Replacement);
	Durin::MarkAsGarbage(SecondMesh);
	Durin::MarkAsGarbage(FirstMesh);
}

TEST_F(FStaticMeshSceneTests, PreviewRejectsMissingAndDegenerateGeometryAndRecovers)
{
	using namespace Durin;
	FMaterialPreviewHarness Harness;
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	auto* Point = DStaticMesh::CreateDebugTriangle();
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
	FMaterialPreviewHarness Harness;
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
