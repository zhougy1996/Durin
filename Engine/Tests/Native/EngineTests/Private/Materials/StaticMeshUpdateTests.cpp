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
#include "Physics/BodySetup.h"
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
	const FObjectKey WorldKey(World), MaterialKey(Material);
	CollectGarbage(EObjectFlags::Standalone);
	WaitForRenderingThread();
	EXPECT_FALSE(WorldKey.ResolveObjectPtr());
	EXPECT_FALSE(MaterialKey.ResolveObjectPtr());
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
