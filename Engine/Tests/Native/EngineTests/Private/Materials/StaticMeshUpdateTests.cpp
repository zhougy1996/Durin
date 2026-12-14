#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "DObject/ObjectHandle.h"
#include "DObject/Package.h"
#include "ExplicitMaterialProgramTestFixture.h"
#include "MaterialTestSupport.h"
#include "DynamicRHI.h"
#include "Components/SplineMeshComponent.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialRenderProxy.h"
#include "Physics/BodySetup.h"
#include "StaticMesh/StaticMeshRenderStateRecreateContext.h"
#include "Asset/AssetCompilingManager.h"


namespace
{
	auto MakeExpandedMaterial(const char* Name) -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Material)) return nullptr;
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
		uint64 HitProxyRevision = 0;
		const Durin::FMaterialRenderProxy* FirstMaterial = nullptr;
	};

	auto CapturePrimitives(Durin::FScene* Scene) -> FPrimitiveSnapshot
	{
		FPrimitiveSnapshot Snapshot;
		Durin::EnqueueRenderCommand("CapturePrimitives",
			[Scene, &Snapshot](Durin::FRHICommandListImmediate&) {
				Scene->UpdateAllPrimitiveSceneInfos();
				Snapshot.Count = Scene->GetPrimitiveSceneInfos().size();
				Snapshot.HitProxyRevision = Scene->GetHitProxyRevision_RenderThread();
				if (Snapshot.Count == 1)
				{
					const auto Materials = Scene->GetPrimitiveSceneInfos().front()->GetProxy().GetUsedMaterials();
					if (!Materials.empty()) Snapshot.FirstMaterial = Materials.front().GetReference();
				}
			});
		WaitForRenderingThread();
		return Snapshot;
	}
}

TEST(FObjectCacheContextTests, ReusesTypedCandidatesForMeshesAndEffectiveMaterialBindings)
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
		EXPECT_EQ(Objects.GetDiagnostics().ScannedObjectCount, 0u);
		const auto First = Objects.GetStaticMeshComponents(Mesh);
		const auto Scanned = Objects.GetDiagnostics().ScannedObjectCount;
		EXPECT_EQ(Scanned, GDObjectArray.GetObjectsOfClass(DStaticMeshComponent::StaticClass(), EObjectQueryScope::LiveOnly).size());
		EXPECT_LT(Scanned, GDObjectArray.GetNum());
		ExpectMembers(Objects.GetStaticMeshComponents(Second), {Dynamic, Detached});
		EXPECT_EQ(Objects.GetDiagnostics().ScannedObjectCount, Scanned);
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Base), {Inherited, Dynamic});
		const auto Total = Scanned + GDObjectArray.GetObjectsOfClass(DPrimitiveComponent::StaticClass(), EObjectQueryScope::LiveOnly).size();
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Other), {Overridden});
		ExpectMembers(Objects.GetPrimitivesAffectedByMaterial(Instance), {Dynamic});
		ExpectMembers(First, {Inherited, Overridden});
		EXPECT_EQ(Objects.GetDiagnostics().ScannedObjectCount, Total);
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
	Harness.Shutdown();
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Second);
	MarkAsGarbage(Base);
	MarkAsGarbage(Other);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FStaticMeshRenderStateRecreateContextTests, UsesRetainedWorldSceneWithoutGlobalEngine)
{
	FRenderSceneHarness Harness;
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("RecreateWithoutGlobalEngine");
	Component->SetStaticMesh(Mesh);
	ASSERT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);

	Durin::DEngine* SavedEngine = Durin::GEngine;
	Durin::GEngine = nullptr;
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
	Durin::GEngine = SavedEngine;

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FStaticMeshRenderStateRecreateContextTests, SkipsUnregisteredReassignedAndGarbageComponents)
{
	FRenderSceneHarness Harness;
	auto* FirstMesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* SecondMesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Registered = Harness.CreateStaticMeshComponent("RecreateRegistered");
	Registered->SetStaticMesh(FirstMesh);
	auto* Unregistered = Durin::NewObject<Durin::DStaticMeshComponent>();
	Unregistered->SetStaticMesh(FirstMesh);
	ASSERT_EQ(CapturePrimitives(Harness.Scene).Count, 1u);

	FPrimitiveSnapshot Reassigned;
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(FirstMesh);
		EXPECT_EQ(CapturePrimitives(Harness.Scene).Count, 0u);
		Registered->SetStaticMesh(SecondMesh);
		Reassigned = CapturePrimitives(Harness.Scene);
		ASSERT_EQ(Reassigned.Count, 1u);
		Durin::MarkAsGarbage(Unregistered);
	}
	EXPECT_EQ(CapturePrimitives(Harness.Scene).HitProxyRevision, Reassigned.HitProxyRevision);

	Registered->UnregisterComponent();
	Durin::MarkAsGarbage(Registered);
	Durin::MarkAsGarbage(SecondMesh);
	Durin::MarkAsGarbage(FirstMesh);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FStaticMeshRenderStateRecreateContextTests, RejectsReusedObjectSlotGeneration)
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
	const auto OldHandle = Durin::MakeObjectHandle(Previous);
	FPrimitiveSnapshot BeforeRestore;
	{
		Durin::FStaticMeshRenderStateRecreateContext Context(Mesh);
		Durin::MarkAsGarbage(Previous);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		auto* Replacement = Durin::Cast<Durin::DStaticMeshComponent>(Owner->AddInstanceComponent(
			Durin::DStaticMeshComponent::StaticClass(), "Replacement"));
		ASSERT_NE(Replacement, nullptr);
		const auto NewHandle = Durin::MakeObjectHandle(Replacement);
		EXPECT_EQ(NewHandle.ObjectIndex, OldHandle.ObjectIndex);
		EXPECT_NE(NewHandle.ObjectSerialNumber, OldHandle.ObjectSerialNumber);
		Replacement->SetStaticMesh(Mesh);
		BeforeRestore = CapturePrimitives(Harness.Scene);
		ASSERT_EQ(BeforeRestore.Count, 1u);
	}
	EXPECT_EQ(CapturePrimitives(Harness.Scene).HitProxyRevision, BeforeRestore.HitProxyRevision);

	Harness.Shutdown();
	Durin::RemoveFromRoot(Mesh);
	Durin::MarkAsGarbage(Mesh);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FStaticMeshUpdateTests, CurrentAssignmentsAndDefaultsDriveLoadedComponentScans)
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
	ASSERT_EQ(Initial.Materials.size(), 1);
	ExpectColorNear(GetMaterialBinding(Initial.Materials[0]).BaseColor, Durin::FVector4f(0.2f, 0.3f, 0.4f, 1.0f));

	RecreateStaticMeshState(SecondMesh);
	const FMaterialSlotsSnapshot UnrelatedUpdate = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(UnrelatedUpdate.Proxy, Initial.Proxy);

	const auto BeforeChange = CapturePrimitives(Harness.Scene);
	FirstMesh->SetMaterialSlotDefaultMaterial(0, Second);
	// One binding command, without a remove/add pair.
	EXPECT_EQ(CapturePrimitives(Harness.Scene).HitProxyRevision, BeforeChange.HitProxyRevision + 1);
	const FMaterialSlotsSnapshot DefaultUpdate = CaptureMaterialSlots(Harness.Scene);

	ExpectColorNear(GetMaterialBinding(DefaultUpdate.Materials[0]).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));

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
	WaitForRenderingThread();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(SecondMesh);
	Durin::MarkAsGarbage(FirstMesh);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FStaticMeshUpdateTests, DefaultMaterialChangesPreserveSplineGeometryAndPendingEdits)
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
		Harness.Scene->GetMaterialQuality()).GetReference());
	EXPECT_EQ(Spline->GetDerivedState(), State);
	EXPECT_EQ(Body->GetRevision(), Revision);

	auto Params = Spline->GetSplineMeshParams();
	Params.EndPosition.z += 3.0;
	Spline->SetSplineMeshParams(Params, false);
	Mesh->SetMaterialSlotDefaultMaterial(0, nullptr);
	const auto Cleared = CapturePrimitives(Harness.Scene);
	EXPECT_EQ(Cleared.Count, 1u);
	EXPECT_EQ(Cleared.FirstMaterial, Initial.FirstMaterial);
	EXPECT_EQ(Cleared.HitProxyRevision, Bound.HitProxyRevision + 1);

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
	EXPECT_EQ(CapturePrimitives(Harness.Scene).HitProxyRevision, Overridden.HitProxyRevision);

	Spline->UnregisterComponent();
	Harness.Shutdown();
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FStaticMeshUpdateTests, LoadedComponentScanSkipsGarbageObjects)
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
	WaitForRenderingThread();
	Durin::MarkAsGarbage(Mesh);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FStaticMeshUpdateTests, LaterScansResolveReusedObjectSlotsByGenerationAndCurrentMesh)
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
	EXPECT_EQ(Durin::ResolveObjectKey(PreviousHandle), nullptr);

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
	WaitForRenderingThread();
	Durin::RemoveFromRoot(SecondMesh);
	Durin::RemoveFromRoot(FirstMesh);
	Durin::MarkAsGarbage(Replacement);
	Durin::MarkAsGarbage(SecondMesh);
	Durin::MarkAsGarbage(FirstMesh);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FStaticMeshUpdateTests, NoRHIStaticMeshDestructionNeedsNoRenderFenceSubmission)
{
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	const Durin::FObjectKey Handle = Durin::FObjectKey(Mesh);

	Durin::MarkAsGarbage(Mesh);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(Handle), nullptr);
}
