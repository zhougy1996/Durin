#include "WorldPartition/RuntimeHashSet/RuntimePartitionGrid.h"
#include "Actors/PostProcessVolume.h"
#include "WorldSceneTestRenderer.h"
#include "NativeCookFixture.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Internal/GarbageCollection.h"
#include "EngineTestEnvironment.h"
#include "Collision/CollisionDebugSubsystem.h"
#include "EndPlayReasonTestSupport.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "DObject/Package.h"
#include "Editor/ActorHierarchyChangeTestSupport.h"
#include "WorldTestSupport.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "WorldPartition/WorldPartitionStreamingSourceComponent.h"
#include "Components/CameraComponent.h"
#include "WorldLevelTestAccess.h"
#include "MapChangeTestAccess.h"
#include "Logging/LogMacros.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/ShapeComponent.h"
#include "NativePackageUnloadTestSupport.h"
#include "ComponentPSOPrecacheTestSupport.h"
#include "Engine/MapChange.h"
#include "Materials/MaterialParameterCollection.h"
#include "Actors/Controller.h"
#include "Actors/GameMode.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Actors/PlayerStart.h"
#include "Modules/ModuleManager.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Asset/Cook.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Asset/Redirector.h"
#include "Engine/WorldSubsystem.h"
#include "Engine/AssetManager.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/StreamableHandle.h"
#include "Texture/Texture2D.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "Misc/MountPathTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Preview/PreviewScene.h"
#include "IRendererModule.h"
#include "Rendering/LightSceneProxy.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/VolumetricCloudSceneProxy.h"
#if DURIN_WORLD_WATER_TESTS
#include "Math/Operations.h"
#include "WaterBodyActor.h"
#include "WaterSubsystem.h"
#endif

namespace
{
	auto CountAttachedChildEntries(const Durin::DSceneComponent* Parent, const Durin::DSceneComponent* Child) -> size_t
	{
		return static_cast<size_t>(std::ranges::count_if(Parent->GetAttachChildren(),
			[Child](const auto& Entry) { return Entry.Get() == Child; }));
	}

	class FWorldSceneLifecycleTestScene final : public Durin::FSceneInterface
	{
	public:
		explicit FWorldSceneLifecycleTestScene(int* InDestructions = nullptr) : Destructions(InDestructions) {}
		~FWorldSceneLifecycleTestScene() override { if (Destructions) ++*Destructions; }
		int* Destructions;
		int Releases = 0;
		auto Release() -> void override { EXPECT_EQ(GetWorld(), nullptr); ++Releases; }
		auto UpdatePrimitiveCustomData(Durin::FPrimitiveComponentId, Durin::FPrimitiveCustomData) -> void override {}
		std::vector<Durin::FInstanceUpdateChangeSet> InstanceUpdates;
		auto UpdatePrimitiveInstances(Durin::FPrimitiveComponentId, Durin::FInstanceUpdateChangeSet Changes) -> void override
		{
			InstanceUpdates.push_back(std::move(Changes));
		}
		auto AddPrimitive(Durin::DPrimitiveComponent*) -> void override {}
		auto RemovePrimitive(Durin::DPrimitiveComponent*) -> void override
		{
			++RemovePrimitiveCount;
		}

		auto AddLight(Durin::DLightComponent* Light) -> void override
		{
			if (const Durin::AActor* Owner = Light->GetOwner();
				Owner && Owner->IsHidden()) return;
			auto TokenStorage = std::make_unique<uint8>(0);
			LastAddedLight = reinterpret_cast<Durin::FLightSceneProxy*>(
				TokenStorage.get()
			);
			++AddLightCount;
			LightLocations[Light] = Light->GetWorldLocation();
			Lights.emplace(Light, std::move(TokenStorage));
			if (AfterAddLight) AfterAddLight();
		}

		auto RemoveLight(Durin::DLightComponent* Light) -> void override
		{
			const auto Found = Lights.find(Light);
			if (Found == Lights.end()) return;
			LastRemovedLight = reinterpret_cast<Durin::FLightSceneProxy*>(
				Found->second.get()
			);
			++RemoveLightCount;
			RetiredLights.push_back(std::move(Found->second));
			Lights.erase(Found);
			LightLocations.erase(Light);
		}

		auto UpdateSkyLighting() -> void override {}
		auto AddSkyLight(Durin::DSkyLightComponent*) -> void override {}
		auto RemoveSkyLight(Durin::DSkyLightComponent*) -> void override {}
		auto AddVolumetricCloud(
			Durin::DVolumetricCloudComponent*
		) -> void override {}
		auto RemoveVolumetricCloud(
			Durin::DVolumetricCloudComponent*
		) -> void override {}

		auto UpdatePrimitiveTransform(Durin::FPrimitiveComponentId, const Durin::FMatrix&) -> void override
		{
		}

		auto UpdatePrimitiveVisibility(Durin::FPrimitiveComponentId, bool) -> void override
		{
		}

		uint32 CollectionUpdates = 0;
		std::shared_ptr<const Durin::FMaterialParameterCollectionSnapshot> Collection;
		auto UpdateMaterialParameterCollection(
			std::shared_ptr<const Durin::FMaterialParameterCollectionSnapshot> Snapshot) -> void override
		{
			++CollectionUpdates;
			Collection = std::move(Snapshot);
		}
		auto RemoveMaterialParameterCollection(Durin::FGuid) -> void override { Collection.reset(); }

		auto UpdateSplineMeshDynamicData(
			Durin::FPrimitiveComponentId,
			Durin::FSplineMeshRenderDynamicData
		) -> void override
		{
		}

		std::function<void()> AfterAddLight;
		uint32 RemovePrimitiveCount = 0;
		uint32 AddLightCount = 0;
		uint32 RemoveLightCount = 0;
		Durin::FLightSceneProxy* LastAddedLight = nullptr;
		Durin::FLightSceneProxy* LastRemovedLight = nullptr;
		std::unordered_map<Durin::DLightComponent*, std::unique_ptr<uint8>> Lights;
		std::unordered_map<Durin::DLightComponent*, Durin::FVector3> LightLocations;
		std::vector<std::unique_ptr<uint8>> RetiredLights;
	};
} // namespace

TEST(FWorldTests, DestroyAllActorsMarksActorsBeforePhysicalRemoval)
{
	Durin::DWorld* World = CreateWorld();
	Durin::TObjectPtr<Durin::AActor> Camera = World->SpawnActor<Durin::ACameraActor>("Camera");
	Durin::TObjectPtr<Durin::AActor> Mesh = World->SpawnActor<Durin::AStaticMeshActor>("Mesh");
	Durin::TObjectPtr<Durin::DActorComponent> CameraComponent = Camera->FindComponentByClass<Durin::DCameraComponent>();
	Durin::TObjectPtr<Durin::DActorComponent> MeshComponent = Mesh->FindComponentByClass<Durin::DStaticMeshComponent>();

	const Durin::FObjectKey CameraKey(Camera.Get()), MeshKey(Mesh.Get());
	const Durin::FObjectKey CameraComponentKey(CameraComponent.Get()), MeshComponentKey(MeshComponent.Get());
	World->GetPersistentLevel()->DestroyAllActors();

	EXPECT_TRUE(World->GetActors().empty());
	EXPECT_FALSE(Camera.IsValid());
	EXPECT_FALSE(Mesh.IsValid());
	EXPECT_FALSE(CameraComponent.IsValid());
	EXPECT_FALSE(MeshComponent.IsValid());
	EXPECT_NE(Camera.Get(), nullptr);
	EXPECT_NE(CameraComponent.Get(), nullptr);

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(CameraKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(MeshKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(CameraComponentKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(MeshComponentKey), nullptr);
}

TEST(FWorldTests, DestroyingWorldCascadesToActorsAndComponents)
{
	Durin::DWorld* World = CreateWorld();
	Durin::ACameraActor* Camera = World->SpawnActor<Durin::ACameraActor>("Camera");
	const Durin::FObjectKey WorldKey(World);
	const Durin::FObjectKey ActorKey(Camera);
	const Durin::FObjectKey ComponentKey(Camera->GetCameraComponent());

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

	EXPECT_EQ(Durin::GDObjectArray.Resolve(WorldKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(ActorKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(ComponentKey), nullptr);
}

TEST(FWorldTests, WorldRejectsMissingAndAlreadyOwnedScenesAndReleasesOnce)
{
	using namespace Durin;
	FWorldSceneLifecycleTestScene Scene;
	FWorldSceneTestRenderer Factory(Scene), Duplicate(Scene);
	auto* Owner = CreateWorld(nullptr, EWorldType::Game, &Factory);
	auto* Rejected = NewObject<DWorld>();
	auto* Missing = NewObject<DWorld>();
	EXPECT_FALSE(Rejected->InitWorld({.Renderer = &Duplicate}));
	EXPECT_FALSE(Missing->InitWorld({.Renderer = &Factory}));
	EXPECT_EQ(Scene.GetWorld(), Owner);
	EXPECT_EQ(Owner->GetRenderScene(), &Scene);
	EXPECT_EQ(Scene.Releases, 0);
	Owner->CleanupWorld();
	Owner->CleanupWorld();
	EXPECT_EQ(Owner->GetRenderScene(), nullptr);
	EXPECT_EQ(Scene.GetWorld(), nullptr);
	for (auto* World : {Owner, Rejected, Missing}) MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Scene.Releases, 1);
}

TEST(FWorldTests, CleaningWorldUnregistersPendingKillComponents)
{
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	Durin::DWorld* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Factory);
	Durin::AStaticMeshActor* Mesh = World->SpawnActor<Durin::AStaticMeshActor>("Mesh");
	ASSERT_NE(Mesh, nullptr);
	Durin::DStaticMeshComponent* Component = Mesh->GetStaticMeshComponent();
	ASSERT_NE(Component, nullptr);

	ASSERT_TRUE(Component->IsRegistered());
	ASSERT_EQ(World->GetRenderScene(), &Scene);
	Scene.RemovePrimitiveCount = 0;

	Durin::MarkObjectHierarchyAsGarbage(World);
	World->CleanupWorld();

	EXPECT_FALSE(Component->IsRegistered());
	EXPECT_EQ(World->GetRenderScene(), nullptr);
	EXPECT_EQ(Scene.RemovePrimitiveCount, 1u);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, PersistentLevelRemainsOwnedAfterCleanupWithoutSceneMembership)
{
	using namespace Durin;
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	auto* Level = World->InitializePersistentLevel();
	ASSERT_NE(Level, nullptr);
	auto* Camera = Level->SpawnActor<ACameraActor>();
	ASSERT_NE(Camera, nullptr);
	EXPECT_EQ(Level->GetOuter(), World.Get());
	EXPECT_EQ(World->GetCurrentLevel(), nullptr);
	EXPECT_TRUE(World->GetLevels().empty());
	ASSERT_TRUE(World->InitWorld());
	EXPECT_EQ(World->GetCurrentLevel(), Level);
	EXPECT_TRUE(Camera->GetRootComponent()->IsRegistered());
	EXPECT_EQ(World->GetLevels().size(), 1u);
	World->CleanupWorld();
	EXPECT_EQ(World->SpawnActor<AActor>(), nullptr);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(World->GetPersistentLevel(), Level);
	EXPECT_EQ(World->GetCurrentLevel(), nullptr);
	EXPECT_FALSE(World->ContainsActor(Camera));
	EXPECT_FALSE(Camera->GetRootComponent()->IsRegistered());
	EXPECT_FALSE(World->AreSubsystemsInitialized());
}

TEST(FWorldTests, DetachingPendingKillLevelUnregistersComponents)
{
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	Durin::DWorld* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Factory);
	Durin::AStaticMeshActor* Mesh = World->SpawnActor<Durin::AStaticMeshActor>("Mesh");
	ASSERT_NE(Mesh, nullptr);
	Durin::DStaticMeshComponent* Component = Mesh->GetStaticMeshComponent();
	ASSERT_NE(Component, nullptr);

	Scene.RemovePrimitiveCount = 0;

	Durin::MarkObjectHierarchyAsGarbage(World->GetCurrentLevel());
	World->CleanupWorld();

	EXPECT_FALSE(Component->IsRegistered());
	EXPECT_EQ(Scene.RemovePrimitiveCount, 1u);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, LightComponentRebuildsAndRetiresExactProxyTokens)
{
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	Durin::DWorld* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Factory);
	auto* Light = World->SpawnActor<Durin::ADirectionalLightActor>("LifecycleLight");
	ASSERT_NE(Light, nullptr);
	auto* Component = Light->GetLightComponent();
	ASSERT_NE(Component, nullptr);
	ASSERT_EQ(Scene.AddLightCount, 1u);
	Durin::FLightSceneProxy* FirstToken = Scene.LastAddedLight;

	Component->SetIntensity(2.0f);
	EXPECT_EQ(Scene.RemoveLightCount, 1u);
	EXPECT_EQ(Scene.LastRemovedLight, FirstToken);
	EXPECT_EQ(Scene.AddLightCount, 2u);
	Durin::FLightSceneProxy* RebuiltToken = Scene.LastAddedLight;
	EXPECT_NE(RebuiltToken, FirstToken);

	Light->SetActorHiddenInGame(true);
	EXPECT_EQ(Scene.RemoveLightCount, 2u);
	EXPECT_EQ(Scene.LastRemovedLight, RebuiltToken);
	EXPECT_TRUE(Scene.Lights.empty());

	Light->SetActorHiddenInGame(false);
	EXPECT_EQ(Scene.AddLightCount, 3u);
	Durin::FLightSceneProxy* VisibleToken = Scene.LastAddedLight;
	Component->UnregisterComponent();
	EXPECT_EQ(Scene.RemoveLightCount, 3u);
	EXPECT_EQ(Scene.LastRemovedLight, VisibleToken);
	EXPECT_TRUE(Scene.Lights.empty());

	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, ComponentReparentUndoRedoRestoresHierarchyTransformsAndLightPublication)
{
	for (const auto Rule : {Durin::EAttachmentTransformRule::KeepRelative, Durin::EAttachmentTransformRule::KeepWorld,
		Durin::EAttachmentTransformRule::SnapToTarget})
	{
		FWorldSceneLifecycleTestScene Scene;
		Durin::FWorldSceneTestRenderer Factory(Scene);
		auto* World = CreateWorld(nullptr, Durin::EWorldType::Editor, &Factory);
		auto* First = World->SpawnActor<Durin::AStaticMeshActor>("FirstParent")->GetRootComponent();
		auto* Second = World->SpawnActor<Durin::AStaticMeshActor>("SecondParent")->GetRootComponent();
		auto* Light = World->SpawnActor<Durin::ADirectionalLightActor>("AttachedLight");
		auto* Child = Light->GetLightComponent();
		auto* Descendant = World->SpawnActor<Durin::AStaticMeshActor>("Descendant")->GetRootComponent();
		First->SetWorldLocation({10.0, 0.0, 0.0});
		Second->SetWorldLocation({20.0, 0.0, 0.0});
		Child->SetRelativeLocation({2.0, 0.0, 0.0});
		Descendant->SetRelativeLocation({3.0, 0.0, 0.0});
		ASSERT_TRUE(Child->AttachToComponent(First, Durin::EAttachmentTransformRule::KeepRelative));
		ASSERT_TRUE(Descendant->AttachToComponent(Child, Durin::EAttachmentTransformRule::KeepRelative));
		Durin::Tests::FTestTransactorOwner Transactions;
		{
			Durin::Tests::FBufferRecording Transaction(Transactions.Get(), {"test", "Reparent component"});
			ASSERT_TRUE(Child->HasAnyObjectFlags(Durin::EObjectFlags::Transactional)) << "child=" << int(Child->GetObjectFlags()) << " outer=" << int(Child->GetOuter()->GetObjectFlags()) << " world=" << int(World->GetWorldType());
			ASSERT_TRUE(Child->Modify());
			ASSERT_TRUE(Child->AttachToComponent(Second, Rule));
		}
		const auto AfterRelative = Child->GetRelativeTransform();
		auto ExpectAttachment = [&](Durin::DSceneComponent* Parent, Durin::DSceneComponent* Other, double X) {
			EXPECT_EQ(Child->GetAttachParent(), Parent);
			EXPECT_EQ(CountAttachedChildEntries(Parent, Child), 1u);
			EXPECT_EQ(CountAttachedChildEntries(Other, Child), 0u);
			EXPECT_EQ(Child->GetWorldLocation(), Durin::FVector3(X, 0.0, 0.0));
			EXPECT_EQ(Descendant->GetWorldLocation(), Durin::FVector3(X + 3.0, 0.0, 0.0));
			ASSERT_TRUE(Scene.LightLocations.contains(Child));
			EXPECT_EQ(Scene.LightLocations.at(Child), Child->GetWorldLocation());
		};
		Durin::Tests::FActorHierarchyChangeObserver Changes(*World->GetCurrentLevel());
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_TRUE(Changes.Consume());
		ExpectAttachment(First, Second, 12.0);
		Second->SetWorldLocation({120.0, 0.0, 0.0});
		ExpectAttachment(First, Second, 12.0);
		First->SetWorldLocation({30.0, 0.0, 0.0});
		ExpectAttachment(First, Second, 32.0);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_TRUE(Changes.Consume());
		const double ReappliedX = 120.0 + AfterRelative.Translation.x;
		ExpectAttachment(Second, First, ReappliedX);
		First->SetWorldLocation({40.0, 0.0, 0.0});
		ExpectAttachment(Second, First, ReappliedX);
		Second->SetWorldLocation({130.0, 0.0, 0.0});
		ExpectAttachment(Second, First, ReappliedX + 10.0);
		ASSERT_TRUE(Transactions->Undo());
		ExpectAttachment(First, Second, 42.0);
		Transactions->Reset();
		World->CleanupWorld();
		Durin::MarkObjectHierarchyAsGarbage(World);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FWorldTests, ComponentDetachUndoRedoRestoresParentAndTransform)
{
	for (const auto Rule : {Durin::EDetachmentTransformRule::KeepRelative, Durin::EDetachmentTransformRule::KeepWorld})
	{
		auto* World = CreateWorld(nullptr, Durin::EWorldType::Editor);
		auto* Parent = World->SpawnActor<Durin::AStaticMeshActor>("Parent")->GetRootComponent();
		auto* Child = World->SpawnActor<Durin::AStaticMeshActor>("Child")->GetRootComponent();
		Parent->SetWorldLocation({10.0, 0.0, 0.0});
		Child->SetRelativeLocation({2.0, 0.0, 0.0});
		ASSERT_TRUE(Child->AttachToComponent(Parent, Durin::EAttachmentTransformRule::KeepRelative));
		Durin::Tests::FTestTransactorOwner Transactions;
		{
			Durin::Tests::FBufferRecording Transaction(Transactions.Get(), {"test", "Detach component"});
			ASSERT_TRUE(Child->HasAnyObjectFlags(Durin::EObjectFlags::Transactional)) << "child=" << int(Child->GetObjectFlags()) << " outer=" << int(Child->GetOuter()->GetObjectFlags()) << " world=" << int(World->GetWorldType());
			ASSERT_TRUE(Child->Modify());
			ASSERT_TRUE(Child->DetachFromComponent(Rule));
		}
		const auto DetachedLocation = Child->GetWorldLocation();
		for (int32 Repeat = 0; Repeat < 2; ++Repeat)
		{
			ASSERT_TRUE(Transactions->Undo());
			EXPECT_EQ(Child->GetAttachParent(), Parent);
			EXPECT_EQ(CountAttachedChildEntries(Parent, Child), 1u);
			EXPECT_EQ(Child->GetWorldLocation(), Parent->GetWorldLocation() + Durin::FVector3(2.0, 0.0, 0.0));
			ASSERT_TRUE(Transactions->Redo());
			EXPECT_EQ(Child->GetAttachParent(), nullptr);
			EXPECT_TRUE(Parent->GetAttachChildren().empty());
			EXPECT_EQ(Child->GetWorldLocation(), DetachedLocation);
			Parent->SetWorldLocation({30.0 + Repeat, 0.0, 0.0});
			EXPECT_EQ(Child->GetWorldLocation(), DetachedLocation);
		}
		Transactions->Reset();
		Durin::MarkObjectHierarchyAsGarbage(World);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FWorldTests, ComponentHierarchyUndoRedoHandlesBothRecordOrders)
{
	for (const bool bParentFirst : {false, true})
	{
		auto* World = CreateWorld(nullptr, Durin::EWorldType::Editor);
		auto* First = World->SpawnActor<Durin::AStaticMeshActor>("First")->GetRootComponent();
		auto* Second = World->SpawnActor<Durin::AStaticMeshActor>("Second")->GetRootComponent();
		First->SetRelativeLocation({1.0, 0.0, 0.0});
		Second->SetWorldLocation({10.0, 0.0, 0.0});
		ASSERT_TRUE(First->AttachToComponent(Second, Durin::EAttachmentTransformRule::KeepRelative));
		Durin::Tests::FTestTransactorOwner Transactions;
		{
			Durin::Tests::FBufferRecording Transaction(Transactions.Get(), {"test", "Reverse hierarchy"});
			(void)(bParentFirst ? Second : First)->Modify();
			(void)(bParentFirst ? First : Second)->Modify();
			ASSERT_TRUE(First->DetachFromComponent(Durin::EDetachmentTransformRule::KeepWorld));
			ASSERT_TRUE(Second->AttachToComponent(First, Durin::EAttachmentTransformRule::KeepWorld));
		}
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(First->GetAttachParent(), Second);
		EXPECT_EQ(Second->GetAttachParent(), nullptr);
		EXPECT_EQ(CountAttachedChildEntries(Second, First), 1u);
		EXPECT_TRUE(First->GetAttachChildren().empty());
		EXPECT_EQ(First->GetWorldLocation(), Durin::FVector3(11.0, 0.0, 0.0));
		EXPECT_EQ(Second->GetWorldLocation(), Durin::FVector3(10.0, 0.0, 0.0));
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Second->GetAttachParent(), First);
		EXPECT_EQ(First->GetAttachParent(), nullptr);
		EXPECT_EQ(CountAttachedChildEntries(First, Second), 1u);
		EXPECT_TRUE(Second->GetAttachChildren().empty());
		First->SetWorldLocation({50.0, 0.0, 0.0});
		EXPECT_EQ(Second->GetWorldLocation(), Durin::FVector3(49.0, 0.0, 0.0));
		Transactions->Reset();
		Durin::MarkObjectHierarchyAsGarbage(World);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FWorldTests, UnregisteredComponentAttachmentUndoRedoRestoresRotationAndScale)
{
	auto* World = CreateWorld(nullptr, Durin::EWorldType::Editor);
	auto* First = World->SpawnActor<Durin::AStaticMeshActor>("First")->GetRootComponent();
	auto* Second = World->SpawnActor<Durin::AStaticMeshActor>("Second")->GetRootComponent();
	auto* Child = World->SpawnActor<Durin::AStaticMeshActor>("Child")->GetRootComponent();
	Child->UnregisterComponent();
	Durin::FTransform ParentTransform;
	ParentTransform.Translation = {10.0, 20.0, 30.0};
	ParentTransform.Rotation = {0.7071067811865476, 0.0, 0.0, 0.7071067811865476};
	ParentTransform.Scale3D = {2.0, 2.0, 2.0};
	First->SetWorldTransform(ParentTransform);
	ParentTransform.Translation = {-10.0, 5.0, 0.0};
	ParentTransform.Rotation = {0.7071067811865476, 0.0, 0.0, -0.7071067811865476};
	ParentTransform.Scale3D = {3.0, 3.0, 3.0};
	Second->SetWorldTransform(ParentTransform);
	Child->SetRelativeLocation({1.0, 2.0, 3.0});
	ASSERT_TRUE(Child->AttachToComponent(First, Durin::EAttachmentTransformRule::KeepRelative));
	const auto BeforeWorld = Child->GetComponentToWorldMatrix();
	Durin::Tests::FTestTransactorOwner Transactions;
	{
		Durin::Tests::FBufferRecording Transaction(Transactions.Get(), {"test", "Reparent unregistered component"});
		ASSERT_TRUE(Child->HasAnyObjectFlags(Durin::EObjectFlags::Transactional)) << "child=" << int(Child->GetObjectFlags()) << " outer=" << int(Child->GetOuter()->GetObjectFlags()) << " world=" << int(World->GetWorldType());
			ASSERT_TRUE(Child->Modify());
		ASSERT_TRUE(Child->AttachToComponent(Second, Durin::EAttachmentTransformRule::KeepRelative));
	}
	const auto AfterWorld = Child->GetComponentToWorldMatrix();
	auto ExpectWorld = [&](const Durin::FMatrix& Expected) {
		const auto Actual = Child->GetComponentToWorldMatrix();
		for (uint32 Column = 0; Column < 4; ++Column)
			for (uint32 Row = 0; Row < 4; ++Row)
				EXPECT_NEAR(Actual[Column][Row], Expected[Column][Row], 1.e-8);
		EXPECT_FALSE(Child->IsRegistered());
	};
	ASSERT_TRUE(Transactions->Undo());
	ExpectWorld(BeforeWorld);
	ASSERT_TRUE(Transactions->Redo());
	ExpectWorld(AfterWorld);
	Transactions->Reset();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, RawHiddenAssignmentHasNoComponentSideEffects)
{
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	Durin::DWorld* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Factory);
	auto* Light = World->SpawnActor<Durin::ADirectionalLightActor>("RawHiddenLight");
	ASSERT_TRUE(Scene.Lights.contains(Light->GetLightComponent()));
	Light->SetHidden(true);
	EXPECT_TRUE(Light->IsHidden());
	EXPECT_TRUE(Scene.Lights.contains(Light->GetLightComponent()));
	Light->PostEditChange();
	EXPECT_TRUE(Scene.Lights.empty());
	Light->SetActorHiddenInGame(false);
	EXPECT_TRUE(Scene.Lights.contains(Light->GetLightComponent()));
	const uint32 Added = Scene.AddLightCount;
	Light->SetActorHiddenInGame(false);
	EXPECT_EQ(Scene.AddLightCount, Added);
	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, ActorVisibilityUndoRedoSynchronizesComponentSceneState)
{
	for (const bool bInitiallyHidden : {false, true})
	{
		FWorldSceneLifecycleTestScene Scene;
		Durin::FWorldSceneTestRenderer Factory(Scene);
		Durin::DWorld* World = CreateWorld(nullptr, Durin::EWorldType::Editor, &Factory);
		auto* Light = World->SpawnActor<Durin::ADirectionalLightActor>("VisibilityLight");
		auto* Mesh = World->SpawnActor<Durin::AStaticMeshActor>("VisibilityMesh");
		// Actor visibility must not overwrite the component's independent visibility.
		Mesh->GetStaticMeshComponent()->SetVisible(false);
		Light->SetActorHiddenInGame(bInitiallyHidden);
		Mesh->SetActorHiddenInGame(bInitiallyHidden);
		Durin::Tests::FTestTransactorOwner Transactions;
		{
			Durin::Tests::FBufferRecording Transaction(Transactions.Get(), {"test", "Toggle actor visibility"});
			(void)Light->Modify();
			(void)Mesh->Modify();
			Light->SetActorHiddenInGame(!bInitiallyHidden);
			Mesh->SetActorHiddenInGame(!bInitiallyHidden);
		}
		auto ExpectVisibility = [&](bool bHidden) {
			EXPECT_EQ(Light->IsHidden(), bHidden);
			EXPECT_EQ(Mesh->IsHidden(), bHidden);
			EXPECT_EQ(Scene.Lights.contains(Light->GetLightComponent()), !bHidden);
			EXPECT_FALSE(Mesh->GetStaticMeshComponent()->IsVisible());
		};
		ExpectVisibility(!bInitiallyHidden);
		ASSERT_TRUE(Transactions->Undo());
		ExpectVisibility(bInitiallyHidden);
		ASSERT_TRUE(Transactions->Redo());
		ExpectVisibility(!bInitiallyHidden);
		ASSERT_TRUE(Transactions->Undo());
		ExpectVisibility(bInitiallyHidden);
		Transactions->Reset();
		World->CleanupWorld();
		Durin::MarkObjectHierarchyAsGarbage(World);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FWorldTests, ReflectedActorVisibilitySynchronizesInteractiveCancelAndHistory)
{
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	Durin::DWorld* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Factory);
	auto* Light = World->SpawnActor<Durin::ADirectionalLightActor>("ReflectedVisibilityLight");
	auto* Hidden = Light->GetClass()->FindPropertyByName("bHidden");
	ASSERT_NE(Hidden, nullptr);
	Light->SetActorHiddenInGame(true);
	Durin::FPropertyValueSnapshot HiddenValue;
	ASSERT_TRUE(Durin::CapturePropertyValue(Hidden, Light, 0, HiddenValue));
	Light->SetActorHiddenInGame(false);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::PropertyEditor::FPropertyEditSession Session;
	const auto Target = Durin::FPropertyEditTarget::ForMember(Light, Hidden);
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), true));
	ASSERT_TRUE(Session.Update(HiddenValue));
	EXPECT_TRUE(Light->IsHidden());
	EXPECT_TRUE(Scene.Lights.empty());
	ASSERT_TRUE(Session.Cancel());
	EXPECT_TRUE(Light->IsHidden());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Light->IsHidden());
	EXPECT_TRUE(Scene.Lights.contains(Light->GetLightComponent()));
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), true));
	ASSERT_TRUE(Session.Update(HiddenValue));
	ASSERT_TRUE(Session.Commit());
	EXPECT_TRUE(Scene.Lights.empty());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Scene.Lights.contains(Light->GetLightComponent()));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(Scene.Lights.empty());
	Transactions->Reset();
	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, InstanceChangesPublishOncePerComponentAndCancelOnWorldCleanup)
{
	using namespace Durin;
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	auto* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Factory);
	auto* Actor = World->SpawnActor<AStaticMeshActor>("InstanceOwner");
	auto* ISM = Cast<DInstancedStaticMeshComponent>(
		Actor->AddInstanceComponent(DInstancedStaticMeshComponent::StaticClass(), "Instances"));
	ASSERT_TRUE(ISM && ISM->IsRegistered());
	std::vector<FStaticMeshRenderInstance> Rows(100);
	for (uint32 i = 0; i < Rows.size(); ++i) Rows[i].Id = i + 1;
	ASSERT_TRUE(ISM->SetRenderInstances(Rows));
	World->SendAllEndOfFrameUpdates();
	ASSERT_EQ(Scene.InstanceUpdates.size(), 1u);
	Scene.InstanceUpdates.clear();

	for (uint32 i = 1; i <= 100; ++i)
		ASSERT_TRUE(ISM->SetInstanceCustomData(100, 0, std::array{float(i)}));
	EXPECT_EQ(ISM->ExportRenderInstances().back().CustomData.Values[0], 100.f);
	EXPECT_TRUE(Scene.InstanceUpdates.empty());
	World->SendAllEndOfFrameUpdates();
	World->SendAllEndOfFrameUpdates();
	ASSERT_EQ(Scene.InstanceUpdates.size(), 1u);
	const auto& Single = std::get<FInstanceDataDelta>(Scene.InstanceUpdates.front()).CustomData;
	ASSERT_EQ(Single.size(), 1u);
	EXPECT_EQ(Single.front().Id.Id, 100u);
	EXPECT_EQ(Single.front().Data.Values[0], 100.f);
	Scene.InstanceUpdates.clear();

	for (const auto& Row : Rows)
		ASSERT_TRUE(ISM->SetInstanceCustomData(Row.Id, 1, std::array{float(Row.Id)}));
	World->SendAllEndOfFrameUpdates();
	ASSERT_EQ(Scene.InstanceUpdates.size(), 1u);
	const auto& Batch = std::get<FInstanceDataDelta>(Scene.InstanceUpdates.front()).CustomData;
	ASSERT_EQ(Batch.size(), Rows.size());
	for (const auto& Update : Batch) EXPECT_EQ(Update.Data.Values[1], float(Update.Id.Id));
	Scene.InstanceUpdates.clear();

	const auto Move = Math::TranslationMatrix(FVector3(3.0, 0.0, 0.0));
	EXPECT_FALSE(ISM->SetInstanceTransform(101, Move));
	EXPECT_FALSE(ISM->SetInstanceTransform(1, FMatrix(0.0)));
	ASSERT_TRUE(ISM->SetInstanceTransform(100, Move));
	ASSERT_TRUE(ISM->SetInstanceTransform(100, Move * Move));
	ASSERT_TRUE(ISM->SetInstanceCustomData(100, 2, std::array{4.f}));
	World->SendAllEndOfFrameUpdates();
	ASSERT_EQ(Scene.InstanceUpdates.size(), 1u);
	const auto& Delta = std::get<FInstanceDataDelta>(Scene.InstanceUpdates.front());
	ASSERT_EQ(Delta.Transforms.size(), 1u);
	EXPECT_EQ(Delta.Transforms.front().Id.Id, 100u);
	EXPECT_EQ(Delta.Transforms.front().LocalToPrimitive, Move * Move);
	ASSERT_EQ(Delta.CustomData.size(), 1u);
	EXPECT_EQ(Delta.CustomData.front().Data.Values[2], 4.f);
	Scene.InstanceUpdates.clear();

	auto Edited = ISM->ExportRenderInstances();
	Edited.front().LocalToPrimitive = Move;
	Edited.back().LocalToPrimitive = FMatrix(0.0);
	EXPECT_FALSE(ISM->SetRenderInstances(Edited));
	EXPECT_EQ(ISM->ExportRenderInstances().front().LocalToPrimitive, FMatrix(1.0));
	Edited.back().LocalToPrimitive = Move * Move;
	ASSERT_TRUE(ISM->SetRenderInstances(Edited));
	World->SendAllEndOfFrameUpdates();
	ASSERT_EQ(Scene.InstanceUpdates.size(), 1u);
	const auto& Bulk = std::get<FInstanceDataDelta>(Scene.InstanceUpdates.front());
	ASSERT_EQ(Bulk.Transforms.size(), 1u);
	EXPECT_EQ(Bulk.Transforms.front().Id.Id, 1u);
	EXPECT_TRUE(Bulk.CustomData.empty());
	Scene.InstanceUpdates.clear();

	ASSERT_TRUE(ISM->SetInstanceTransform(99, Move));
	ASSERT_TRUE(ISM->SetInstanceCustomData(100, 0, std::array{2.f}));
	ASSERT_TRUE(ISM->RemoveRenderInstance(100));
	ASSERT_TRUE(ISM->SetInstanceCustomData(99, 0, std::array{3.f}));
	World->SendAllEndOfFrameUpdates();
	ASSERT_EQ(Scene.InstanceUpdates.size(), 1u);
	EXPECT_TRUE(std::holds_alternative<FStaticMeshRenderInstances>(Scene.InstanceUpdates.front()));
	Scene.InstanceUpdates.clear();

	ASSERT_TRUE(ISM->SetInstanceCustomData(99, 0, std::array{4.f}));
	ISM->MarkRenderStateDirty();
	World->CleanupWorld();
	World->SendAllEndOfFrameUpdates();
	EXPECT_TRUE(Scene.InstanceUpdates.empty());
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, ComponentIdsRemainStableAcrossRenderStateAndRegistrationChanges)
{
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	Durin::DWorld* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Factory);
	auto* Mesh = World->SpawnActor<Durin::AStaticMeshActor>("IdentityMesh")->GetStaticMeshComponent();
	auto* Light = World->SpawnActor<Durin::ADirectionalLightActor>("IdentityLight")->GetLightComponent();
	const auto PrimitiveId = Mesh->GetPrimitiveComponentId();
	const auto LightId = Light->GetLightComponentId();
	ASSERT_TRUE(PrimitiveId.IsValid());
	ASSERT_TRUE(LightId.IsValid());

	const auto Before = Scene.RemovePrimitiveCount;
	Mesh->SetCastShadow(false);
	Mesh->SetRenderInMainPass(false);
	EXPECT_EQ(Scene.RemovePrimitiveCount, Before);
	World->SendAllEndOfFrameUpdates();
	World->SendAllEndOfFrameUpdates();
	EXPECT_EQ(Scene.RemovePrimitiveCount, Before + 1);
	Mesh->RecreateRenderState();
	Light->SetIntensity(2.0f);
	EXPECT_EQ(Mesh->GetPrimitiveComponentId(), PrimitiveId);
	EXPECT_EQ(Light->GetLightComponentId(), LightId);
	Mesh->UnregisterComponent();
	Light->UnregisterComponent();
	EXPECT_EQ(Mesh->GetPrimitiveComponentId(), PrimitiveId);
	EXPECT_EQ(Light->GetLightComponentId(), LightId);
	Mesh->RegisterComponent();
	Light->RegisterComponent();
	EXPECT_EQ(Mesh->GetPrimitiveComponentId(), PrimitiveId);
	EXPECT_EQ(Light->GetLightComponentId(), LightId);

	auto* OtherMesh = World->SpawnActor<Durin::AStaticMeshActor>("OtherMesh")->GetStaticMeshComponent();
	auto* OtherLight = World->SpawnActor<Durin::ADirectionalLightActor>("OtherLight")->GetLightComponent();
	EXPECT_NE(OtherMesh->GetPrimitiveComponentId(), PrimitiveId);
	EXPECT_NE(OtherLight->GetLightComponentId(), LightId);
	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FEngineObjectTests, EngineAndWorldHaveReflectedOwnership)
{
	Durin::DEngine* Engine = Durin::NewObject<Durin::DEngine>();
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>(Engine, "MainWorld");
	EXPECT_TRUE(World->InitWorld());
	const Durin::FObjectKey EngineKey(Engine);
	const Durin::FObjectKey WorldKey(World);

	EXPECT_EQ(Engine->GetClass(), Durin::DEngine::StaticClass());
	EXPECT_EQ(World->GetClass(), Durin::DWorld::StaticClass());
	EXPECT_EQ(World->GetOuter(), Engine);

	Durin::MarkObjectHierarchyAsGarbage(Engine);
	EXPECT_EQ(EngineKey.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(WorldKey.ResolveObjectPtr(), nullptr);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(EngineKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(WorldKey), nullptr);
}

TEST(FEngineObjectTests, RootedEngineSurvivesGarbageCollection)
{
	Durin::DEngine* Engine = Durin::NewObject<Durin::DEngine>();
	const Durin::FObjectKey EngineKey(Engine);

	Durin::AddToRoot(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(EngineKey), Engine);

	Durin::RemoveFromRoot(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(EngineKey), nullptr);
}

TEST(FEngineObjectTests, GameEngineHasConcreteRuntimeClass)
{
	Durin::DGameEngine* Engine = Durin::NewObject<Durin::DGameEngine>();

	EXPECT_EQ(Engine->GetClass(), Durin::DGameEngine::StaticClass());
	EXPECT_TRUE(Engine->IsA<Durin::DEngine>());

	Durin::MarkObjectHierarchyAsGarbage(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

namespace
{
	// Supplies CPU-only scene ownership so preview retirement can be tested without a GPU host.
	class FPreviewLifecycleRenderer : public Durin::IRendererModule
	{
	public:
		int RenderCalls = 0;
		int DestroyedScenes = 0;
		std::function<void()> BeforeCreateScene, OnRegisterLight;
		auto CreateScene() -> Durin::FScenePtr override
		{
			if (BeforeCreateScene) BeforeCreateScene();
			auto* NewScene = new FWorldSceneLifecycleTestScene(&DestroyedScenes);
			NewScene->AfterAddLight = OnRegisterLight;
			return {NewScene, Durin::FSceneDeleter([](Durin::FSceneInterface* Scene) { delete Scene; })};
		}
		auto AllocateViewState() -> Durin::FSceneViewStateReference override { return {}; }
		auto InvalidateViewState(Durin::FSceneViewStateInterface*) -> void override {}
		auto InvalidateAllViewStates() -> void override {}
		auto RenderViewFamily_RenderThread(Durin::FRHICommandListImmediate&, const Durin::FSceneViewFamily&, Durin::FRHITexture*) -> Durin::FSceneViewFamilyResult override
		{
			++RenderCalls;
			return {.Result = Durin::ERenderViewResult::Success};
		}
	};
	class FPreviewLifecycleEngine : public Durin::DEngine
	{
	public:
		FPreviewLifecycleEngine(Durin::IRendererModule& Renderer) : DEngine(Durin::FObjectInitializer::Get()) { RendererModule = &Renderer; }
	};
}

TEST(FWorldTests, PreviewConstructionUnwindsWhenSceneCreationThrows)
{
	FPreviewLifecycleRenderer Renderer;
	FPreviewLifecycleEngine Engine(Renderer);
	Durin::Testing::FEngineTestEnvironment EngineEnv(&Engine);
	Renderer.BeforeCreateScene = [] { throw std::runtime_error("Preview creation failed"); };
	EXPECT_THROW(Durin::FPreviewScene Preview("ThrowingPreview"), std::runtime_error);
	Renderer.BeforeCreateScene = {};
	Durin::FPreviewScene Retry("ThrowingPreview");
	EXPECT_TRUE(Retry.IsAvailable());
}

TEST(FWorldTests, PreviewHostInitializesAndRetiresServicesWithoutAPlayLifetime)
{
	Durin::FWorldSubsystemRegistration CollisionDebug({.Type = Durin::DCollisionDebugSubsystem::StaticClass()});
	FPreviewLifecycleRenderer Renderer;
	FPreviewLifecycleEngine Engine(Renderer);
	Durin::Testing::FEngineTestEnvironment EngineEnv(&Engine);
	Durin::DCollisionDebugSubsystem* Service = nullptr;
	bool bRetired = false;
	Durin::FObjectReferencePurgeRegistration Observer([&](Durin::DObject& Object) {
		if (&Object != Service) return;
		bRetired = true;
		EXPECT_TRUE(Service->GetWorld()->IsShutdownRequested());
	});
	{
		Durin::FPreviewScene Preview("SubsystemPreview");
		EXPECT_TRUE(Preview.IsAvailable()) << Preview.GetDiagnostic();
		if (Preview.IsAvailable())
		{
			EXPECT_EQ(Preview.GetWorld()->GetWorldType(), Durin::EWorldType::EditorPreview);
			EXPECT_TRUE(Preview.GetWorld()->AreSubsystemsInitialized());
			EXPECT_EQ(Preview.GetWorld()->GetRenderScene()->GetWorld(), Preview.GetWorld());
			EXPECT_FALSE(Preview.GetWorld()->HasBegunPlay());
			auto* Debug = Preview.GetWorld()->GetSubsystem<Durin::DCollisionDebugSubsystem>();
			EXPECT_NE(Debug, nullptr);
			Service = Debug;
		}
	}
	EXPECT_TRUE(bRetired);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, ActorModifyRecordsTheNativeRootTransform)
{
	using namespace Durin; using namespace Durin;
	auto* World = CreateWorld(nullptr, EWorldType::Editor);
	auto* Actor = World->SpawnActor<AStaticMeshActor>("ActorModifyTransform");
	Tests::FTestTransactorOwner Transactions;
	{
		Durin::Tests::FBufferRecording Scope(Transactions.Get(), {"test", "Move actor through Modify"});
		ASSERT_TRUE(Actor->Modify());
		FTransform Transform = Actor->GetActorTransform(); Transform.Translation = {7.0, 8.0, 9.0};
		Actor->SetActorTransform(Transform);
	}
	ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(Actor->GetActorTransform().Translation, FVector3(0.0));
	ASSERT_TRUE(Transactions->Redo()); EXPECT_EQ(Actor->GetActorTransform().Translation, FVector3(7.0, 8.0, 9.0));
	Transactions->Reset(); MarkObjectHierarchyAsGarbage(World); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, EditorAndPlayPublishTheSameCollectionToSeparateScenes)
{
	using namespace Durin;
	FWorldSubsystemRegistration Registration({.Type = DMaterialParameterCollectionSubsystem::StaticClass()});
	FPreviewLifecycleRenderer Renderer;
	auto* Editor = CreateWorld(nullptr, EWorldType::Editor, &Renderer);
	auto* Play = CreateWorld(nullptr, EWorldType::PIE, &Renderer);
	auto* Collection = NewObject<DMaterialParameterCollection>();
	const FMaterialParameterCollectionDeclaration Value{.Id = FGuid::NewGuid(), .Name = "Value", .DisplayName = "Value"};
	ASSERT_TRUE(Collection->SetDeclarations(std::array{Value}));
	for (auto* World : {Editor, Play})
	{
		auto* State = World->GetSubsystem<DMaterialParameterCollectionSubsystem>();
		ASSERT_NE(State, nullptr);
		auto* Scene = static_cast<FWorldSceneLifecycleTestScene*>(World->GetRenderScene());
		const float Final = World == Editor ? 1.0f : 2.0f;
		ASSERT_TRUE(State->SetValue(*Collection, Value.Name, FVector4(5.0)));
		ASSERT_TRUE(State->SetValue(*Collection, Value.Name, FVector4(Final)));
		EXPECT_EQ(Scene->CollectionUpdates, 0u);
		World->SendAllEndOfFrameUpdates();
		ASSERT_EQ(Scene->CollectionUpdates, 1u);
		ASSERT_TRUE(Scene->Collection);
		const auto& Fields = Scene->Collection->Layout.UniformLayout.Fields;
		ASSERT_EQ(Fields.size(), 1u);
		const auto Offset = Fields.front().Offset;
		ASSERT_GE(Scene->Collection->Payload.size(), Offset + sizeof(float));
		float Packed;
		std::memcpy(&Packed, Scene->Collection->Payload.data() + Offset, sizeof(Packed));
		EXPECT_EQ(Packed, Final);
		ASSERT_TRUE(State->SetValue(*Collection, Value.Name, FVector4(Final)));
		World->SendAllEndOfFrameUpdates();
		EXPECT_EQ(Scene->CollectionUpdates, 1u);
	}
	const auto EditorSnapshot = static_cast<FWorldSceneLifecycleTestScene*>(Editor->GetRenderScene())->Collection;
	const auto PlaySnapshot = static_cast<FWorldSceneLifecycleTestScene*>(Play->GetRenderScene())->Collection;
	ASSERT_TRUE(EditorSnapshot && PlaySnapshot);
	EXPECT_NE(EditorSnapshot->Payload, PlaySnapshot->Payload);
	Play->CleanupWorld();
	EXPECT_EQ(static_cast<FWorldSceneLifecycleTestScene*>(Editor->GetRenderScene())->Collection, EditorSnapshot);
	auto* State = Editor->GetSubsystem<DMaterialParameterCollectionSubsystem>();
	ASSERT_TRUE(State->ClearValue(*Collection, Value.Name));
	ASSERT_TRUE(Collection->SetDefaultValue(Value.Id, FVector4(3.0)));
	ASSERT_TRUE(Collection->SetDefaultValue(Value.Id, FVector4(4.0)));
	auto* Scene = static_cast<FWorldSceneLifecycleTestScene*>(Editor->GetRenderScene());
	EXPECT_EQ(Scene->CollectionUpdates, 1u);
	Editor->SendAllEndOfFrameUpdates();
	EXPECT_EQ(Scene->CollectionUpdates, 2u);
	const auto Defaults = Collection->BuildDefaultPayload();
	ASSERT_TRUE(Defaults);
	EXPECT_EQ(Scene->Collection->Payload, *Defaults);
	Editor->CleanupWorld();
	MarkObjectHierarchyAsGarbage(Editor);
	MarkObjectHierarchyAsGarbage(Play);
	MarkObjectHierarchyAsGarbage(Collection);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, ActiveWorldSelectionPreservesPlayingComponentLifecycleAndBoundTimers)
{
	FPreviewLifecycleRenderer Renderer;
	FPreviewLifecycleEngine Engine(Renderer);
	auto* World = CreateWorld(nullptr, Durin::EWorldType::Game, &Renderer);
	auto* Other = CreateWorld(nullptr, Durin::EWorldType::PIE, &Renderer);
	auto& First = *static_cast<FWorldSceneLifecycleTestScene*>(World->GetRenderScene());
	auto& Second = *static_cast<FWorldSceneLifecycleTestScene*>(Other->GetRenderScene());
	ASSERT_TRUE(Engine.SetWorld(World));
	EXPECT_EQ(Engine.GetMainScene(), &First);
	auto* Actor = World->SpawnActor<Durin::ADirectionalLightActor>("ReregisterLight");
	auto* Component = Actor->GetLightComponent();
	EXPECT_TRUE(World->TryStartPlay());
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	int Calls = 0;
	const auto Timer = World->GetTimerManager().SetTimerForObjectNextTick(Component, [&](Durin::DObject&) { ++Calls; });
	ASSERT_TRUE(Engine.SetWorld(Other));
	EXPECT_EQ(Engine.GetMainScene(), &Second);
	EXPECT_EQ(First.GetWorld(), World);
	EXPECT_EQ(Second.GetWorld(), Other);
	EXPECT_TRUE(Component->IsRegistered());
	EXPECT_TRUE(Component->HasBeenInitialized());
	EXPECT_TRUE(Component->HasBegunPlay());
	EXPECT_EQ(First.RemoveLightCount, 0u);
	EXPECT_EQ(Second.AddLightCount, 0u);
	EXPECT_EQ(First.Lights.size(), 1u);
	EXPECT_TRUE(World->GetTimerManager().IsTimerActive(Timer));
	World->Tick({.DeltaSeconds = 0.1f}); EXPECT_EQ(Calls, 1);
	Engine.SetWorld(nullptr);
	Other->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(Other);
	World->EndPlay();
	World->CleanupWorld();
	EXPECT_EQ(Renderer.DestroyedScenes, 2);
	 Durin::MarkObjectHierarchyAsGarbage(World); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

namespace Durin
{
	class FMapChangeQueryActor : public AActor
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FMapChangeQueryActor, AActor, FMapChangeQueryActor::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FMapChangeQueryActor)
	public:
		explicit FMapChangeQueryActor(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto BeginPlay() -> void override
		{
			Super::BeginPlay();
			if (OnBegin) OnBegin(*this);
		}
		auto EndPlay(EEndPlayReason Reason) -> void override
		{
			Super::EndPlay(Reason);
			if (OnEnd) OnEnd(*this);
		}
		inline static std::function<void(AActor&)> OnBegin, OnEnd;
	};
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FMapChangeQueryActor)
}

TEST(FWorldTests, CanceledMapChangePreservesTheActiveWorldAndCompletesAtTheFrameBoundary)
{
	using namespace Durin;
	const std::array MountDefinitions{FMountPoint{.VirtualRoot = "/SceneCancellation/", .Owner = EMountOwner::Test,
		.Root = std::filesystem::current_path()}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	auto* Previous = CreateWorld(Host.Get(), EWorldType::Editor);
	Host->SetWorld(Previous);
	auto* Level = Previous->GetCurrentLevel();
	FSoftObjectPath Path;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/SceneCancellation/Candidate.Candidate", Path));
	int Completions = 0;
	ASSERT_TRUE(Host->OpenLevel({.Path = Path,
		.OnComplete = [&](const FMapChangeProgress& Progress) {
			++Completions;
			EXPECT_EQ(Progress.Phase, EMapChangePhase::Canceled);
			EXPECT_FALSE(Host->IsPreparingMapChange());
		}}));
	EXPECT_FALSE(Host->OpenLevel({.Path = Path}));
	EXPECT_FALSE(Host->OpenLevel(Path));
	EXPECT_TRUE(Host->IsPreparingMapChange());
	EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Preflight);
	EXPECT_EQ(Host->GetWorld(), Previous);
	Host->CancelPendingMapChange();
	Host->CancelPendingMapChange();
	EXPECT_EQ(Completions, 0);
	EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Canceled);
	FMapChangeTestAccess::Tick(*Host);
	FMapChangeTestAccess::Tick(*Host);
	EXPECT_EQ(Completions, 1);
	EXPECT_FALSE(Host->IsPreparingMapChange());
	EXPECT_EQ(Host->GetWorld(), Previous);
	EXPECT_EQ(Previous->GetCurrentLevel(), Level);
	EXPECT_FALSE(Previous->IsShutdownRequested());
	const auto Completed = Host->GetMapChangeProgress();
	ASSERT_TRUE(Completed);
	EXPECT_EQ(Completed->Phase, EMapChangePhase::Canceled);
	EXPECT_EQ(Host->GetMapChangeProgress()->ElapsedSeconds, Completed->ElapsedSeconds);
	Host->PreExit();
	EXPECT_FALSE(Host->OpenLevel({.Path = Path}));
	EXPECT_FALSE(Host->OpenLevel(Path));
	auto* Retired = Host.Get();
	Host.Reset();
	MarkObjectHierarchyAsGarbage(Retired);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, MapChangeCompletionCanStartAnotherChangeWithoutOverwritingItsProgress)
{
	using namespace Durin;
	const std::array MountDefinitions{FMountPoint{.VirtualRoot = "/SceneCompletion/", .Owner = EMountOwner::Test,
		.Root = std::filesystem::current_path()}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FSoftObjectPath Path;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/SceneCompletion/Candidate.Candidate", Path));
	uint64 FirstId = 0;
	int Completions = 0;
	ASSERT_TRUE(Host->OpenLevel({.Path = Path, .OnComplete = [&](const FMapChangeProgress& Progress) {
		++Completions;
		EXPECT_EQ(Progress.Id, FirstId);
		EXPECT_TRUE(Host->OpenLevel({.Path = Path}));
		EXPECT_NE(Host->GetMapChangeProgress()->Id, Progress.Id);
	}}));
	FirstId = Host->GetMapChangeProgress()->Id;
	Host->CancelPendingMapChange();
	FMapChangeTestAccess::Tick(*Host);
	EXPECT_EQ(Completions, 1);
	EXPECT_TRUE(Host->IsPreparingMapChange());
	EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Preflight);
	Host->CancelPendingMapChange();
	FMapChangeTestAccess::Tick(*Host);
	EXPECT_EQ(Completions, 1);
	Host->PreExit();
	auto* Retired = Host.Get(); Host.Reset(); MarkObjectHierarchyAsGarbage(Retired); CollectGarbage(Durin::EObjectFlags::Standalone);
}

#if DURIN_WORLD_WATER_TESTS
TEST(FWaterBodyWorldTests, QueriesOceanLakeAndRiverWithoutRendering)
{
	using namespace Durin;
	FModuleManager::Get().LoadModuleChecked("Water");
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	const std::shared_ptr<void> Cleanup(nullptr, [&](void*) { World->CleanupWorld(); });
	World->InitWorld();
	auto* Water = World->GetSubsystem<DWaterSubsystem>();
	ASSERT_NE(Water, nullptr);
	auto* Level = World->GetPersistentLevel();
	ASSERT_FALSE(World->GetRenderScene());

	auto* Ocean = Level->SpawnActor<AOceanActor>();
	auto* Lake = Level->SpawnActor<ALakeActor>("LakeB");
	auto* River = Level->SpawnActor<ARiverActor>();
	ASSERT_TRUE(Ocean && Lake && River);
	ASSERT_TRUE(Ocean->SetActorLocation({0, 0, 2}));
	const FWaterBoundary Island{.Vertices = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
	ASSERT_TRUE(Ocean->GetWaterBody()->SetCoverage({10000, 10000}, {Island}));
	EXPECT_FALSE(Water->QueryWater({0, 0, 50}, .75));
	EXPECT_FALSE(Water->QueryWater({1, 0, 50}, .75));
	EXPECT_FALSE(Water->QueryWater({6000, 0, 50}, .75));
	const auto OpenWater = Water->QueryWater({1000, 0, 50}, .75);
	ASSERT_TRUE(OpenWater);
	EXPECT_EQ(OpenWater->Body, Ocean->GetWaterBody());
	EXPECT_DOUBLE_EQ(OpenWater->SurfacePosition.z, 2);

	ASSERT_TRUE(Lake->SetActorLocation({20, 0, 4}));
	const FWaterBoundary LakeBoundary{.Vertices = {{-3, -3}, {3, -3}, {3, 3}, {-3, 3}}};
	ASSERT_TRUE(Lake->GetWaterBody()->SetBoundary(LakeBoundary));
	Lake->GetWaterBody()->SetPriority(1);
	const auto LakeSample = Water->QueryWater({20, 0, -50}, .75);
	ASSERT_TRUE(LakeSample);
	EXPECT_EQ(LakeSample->Body, Lake->GetWaterBody());
	EXPECT_DOUBLE_EQ(LakeSample->BasePosition.z, 4);
	EXPECT_EQ(LakeSample->FlowVelocity, FVector3(0));
	auto* EarlierLake = Level->SpawnActor<ALakeActor>("LakeA");
	ASSERT_NE(EarlierLake, nullptr);
	ASSERT_TRUE(EarlierLake->SetActorLocation({20, 0, 4}));
	ASSERT_TRUE(EarlierLake->GetWaterBody()->SetBoundary(LakeBoundary));
	EarlierLake->GetWaterBody()->SetPriority(1);
	const auto Tie = Water->QueryWater({20, 0, 0}, .75);
	ASSERT_TRUE(Tie);
	EXPECT_EQ(Tie->Body, EarlierLake->GetWaterBody());
	ASSERT_TRUE(Level->DestroyActor(EarlierLake));

	ASSERT_TRUE(River->GetWaterBody()->SetPoints({
		{.Position = {12, 0, 6}, .Width = 2, .Speed = 1}, {.Position = {22, 0, 4}, .Width = 4, .Speed = 3}}));
	River->GetWaterBody()->SetPriority(2);
	const auto RiverSample = Water->QueryWater({20, 0, 100}, .75);
	ASSERT_TRUE(RiverSample);
	EXPECT_EQ(RiverSample->Body, River->GetWaterBody());
	EXPECT_NEAR(RiverSample->SurfacePosition.z, 4.4, 1.e-9);
	EXPECT_NEAR(Math::Length(RiverSample->FlowVelocity), 2.6, 1.e-9);
	EXPECT_LT(RiverSample->FlowVelocity.z, 0);
	EXPECT_GT(RiverSample->SurfaceNormal.x, 0);
	EXPECT_FALSE(River->GetWaterBody()->QueryWater({20, 2, 0}, .75));
	EXPECT_FALSE(River->GetWaterBody()->QueryWater({23, 0, 0}, .75));
	EXPECT_FALSE(River->GetWaterBody()->SetPoints({{.Position = {0, 0, 0}}, {.Position = {0, 0, 2}}}));
	const auto Preserved = River->GetWaterBody()->QueryWater({20, 0, 0}, .75);
	ASSERT_TRUE(Preserved);
	EXPECT_EQ(Preserved->SurfacePosition, RiverSample->SurfacePosition);
	ASSERT_TRUE(River->GetWaterBody()->SetPoints({
		{.Position = {12, 0, 8}, .Width = 6, .Speed = 4}, {.Position = {22, 0, 6}, .Width = 6, .Speed = 4}}));
	const auto Widened = Water->QueryWater({20, 2, 0}, .75);
	ASSERT_TRUE(Widened);
	EXPECT_EQ(Widened->Body, River->GetWaterBody());
	EXPECT_NEAR(Widened->SurfacePosition.z, 6.4, 1.e-9);
	EXPECT_NEAR(Math::Length(Widened->FlowVelocity), 4., 1.e-9);
	const auto Edges = River->GetWaterBody()->GetCoverageEdges();
	EXPECT_TRUE(std::ranges::any_of(Edges, [](const auto& Edge) {
		return Edge.first.y == 3 && Edge.second.y == 3;
	}));
	ASSERT_TRUE(Level->DestroyActor(River));
	const auto AfterRemoval = Water->QueryWater({20, 0, 100}, .75);
	ASSERT_TRUE(AfterRemoval);
	EXPECT_EQ(AfterRemoval->Body, Lake->GetWaterBody());

	auto* Waves = NewObject<DWaterWaves>();
	Ocean->GetWaterBody()->SetWaveAsset(Waves);
	const auto Animated = Water->QueryWater({1000, 0, 50}, .75);
	ASSERT_TRUE(Animated);
	EXPECT_NE(Animated->SurfacePosition.z, Animated->BasePosition.z);
	FTransform OceanTransform;
	OceanTransform.Translation = {200, -50, 2};
	OceanTransform.Rotation = FQuat(std::cos(.4), 0, 0, std::sin(.4));
	ASSERT_TRUE(Ocean->SetActorTransform(OceanTransform));
	const auto Moved = Water->QueryWater({1000, 0, -50}, .75);
	ASSERT_TRUE(Moved);
	EXPECT_EQ(Moved->SurfacePosition, Animated->SurfacePosition);
	EXPECT_EQ(Moved->SurfaceNormal, Animated->SurfaceNormal);
	EXPECT_FALSE(Water->QueryWater({1000, 0, 0}, std::numeric_limits<double>::infinity()));
}
#endif

static auto TickTravelFrame(Durin::DEngine& Host) -> void
{
	Durin::FMapChangeTestAccess::Tick(Host);
	if (Durin::Private::IsFullPurgeRequested())
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, TravelBetweenCheckedInSingleLevelWorldMaps)
{
	using namespace Durin;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", FPaths::RootDir() + "Sandbox/Content/", true, false);
	Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir(), true, false);
	ASSERT_TRUE(RefreshAssetRegistry());

	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	const char* Itinerary[] = {"NewLevel", "GrayboxStage15", "GPUInstanceCulling64", "NewLevel"};
	for (const char* Name : Itinerary)
	{
		FPackagePath Package;
		ASSERT_TRUE(FPackagePath::TryCreate(std::string("/Game/Levels/") + Name, Package));
		FSoftObjectPath Map;
		const auto Resolved = ResolveLevelPackage(Package, Map);
		ASSERT_TRUE(Resolved) << Resolved.error().ToString();
		TStrongObjectPtr<DWorld> Previous(Host->GetWorld());
		TStrongObjectPtr<AActor> PreviousActor;
		if (Previous)
		{
			PreviousActor.Reset(Previous->SpawnActor<AActor>("TravelMarker"));
			ASSERT_TRUE(PreviousActor && Previous->ContainsActor(PreviousActor.Get()));
		}
		ASSERT_TRUE(Host->OpenLevel({.Path = Map}));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (Host->IsPreparingMapChange() && std::chrono::steady_clock::now() < Deadline)
		{
			TickTravelFrame(*Host);
			ProcessAsyncLoading(10, 100);
			std::this_thread::yield();
		}
		const auto Progress = Host->GetMapChangeProgress();
		ASSERT_TRUE(Progress);
		ASSERT_EQ(Progress->Phase, EMapChangePhase::Committed) << Progress->Diagnostic;
		auto* Current = Host->GetWorld();
		ASSERT_TRUE(Current && Current != Previous.Get());
		EXPECT_EQ(Current->GetWorldPartition(), nullptr);
		EXPECT_TRUE(Current->GetStreamingLevels().empty());
		ASSERT_EQ(Current->GetLevels().size(), 1u);
		EXPECT_EQ(Current->GetCurrentLevel(), Current->GetPersistentLevel());
		EXPECT_EQ(Current->FindActorByName("TravelMarker"), nullptr);
		EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Current), 0u);
		if (std::string_view(Name) == "GPUInstanceCulling64")
		{
			bool bFoundCamera = false;
			for (const auto& Actor : Current->GetPersistentLevel()->GetActors())
			{
				const auto* Camera = Cast<ACameraActor>(Actor.Get());
				if (!Camera) continue;
				bFoundCamera = true;
				const auto* Component = Camera->GetCameraComponent();
				EXPECT_EQ(Component->PostProcessBlendWeight, 1.f);
				EXPECT_FALSE(Component->PostProcessSettings.bOverride_ExposureEV);
				EXPECT_TRUE(Component->PostProcessSettings.WeightedBlendables.empty());
			}
			EXPECT_TRUE(bFoundCamera);
		}
		if (PreviousActor) EXPECT_FALSE(Current->ContainsActor(PreviousActor.Get()));
	}
	FAssetCompilingManager::Get().FinishAllCompilation();
	Host->PreExit();
	MarkObjectHierarchyAsGarbage(Host.Get());
	Host.Reset();
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, GameTravelSelectsTheDestinationModeBeforePublishingTheWorld)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("TravelGameMode");
	const std::array MountDefinitions{FMountPoint{.VirtualRoot = "/TravelGameMode/", .Owner = EMountOwner::Test, .Root = Root}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FPackagePath Map;
	ASSERT_TRUE(FPackagePath::TryCreate("/TravelGameMode/Destination", Map));
	DWorld* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Map, Source));
	ASSERT_NE(Source->GetPersistentLevel()->SpawnActor<APlayerStart>("Start"), nullptr);
	const auto Path = Testing::MakePackageLeafAssetObjectPathForTests(Map);

	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	auto FinishTravel = [&] {
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (Host->IsPreparingMapChange() && std::chrono::steady_clock::now() < Deadline)
		{
			ProcessAsyncLoading();
			TickTravelFrame(*Host);
			std::this_thread::yield();
		}
		return Host->GetMapChangeProgress();
	};
	Source->DefaultGameMode = AGameMode::StaticClass()->GetQualifiedName();
	TStrongObjectPtr<DWorld> UnsavedSource(Source);
	ASSERT_TRUE(Host->OpenLevel({.Path = Path, .bStartPlay = true}));
	auto Progress = FinishTravel();
	ASSERT_TRUE(Progress);
	ASSERT_EQ(Progress->Phase, EMapChangePhase::Committed) << Progress->Diagnostic;
	auto* Active = Host->GetWorld();
	ASSERT_NE(Active->GetGameMode(), nullptr);
	EXPECT_EQ(Active->GetGameMode()->GetClass(), AGameMode::StaticClass());
	Active->SetPaused(true);
	TWeakObjectPtr<DWorld> Departing(Active);

	Source->DefaultGameMode = AActor::StaticClass()->GetQualifiedName();
	ASSERT_TRUE(Host->OpenLevel(Path));
	Progress = FinishTravel();
	ASSERT_TRUE(Progress);
	EXPECT_EQ(Progress->Phase, EMapChangePhase::Failed);
	EXPECT_NE(Progress->Diagnostic.find("Durin::AActor"), std::string::npos) << Progress->Diagnostic;
	EXPECT_EQ(Host->GetWorld(), Active);
	EXPECT_TRUE(Active->HasBegunPlay());
	EXPECT_TRUE(Active->IsPaused());

	const int Released = Renderer.DestroyedScenes;
	int Created = 0;
	DWorld* Destination = nullptr;
	Renderer.BeforeCreateScene = [&] {
		++Created;
		Destination = Host->GetWorld();
		ASSERT_NE(Destination, nullptr);
		EXPECT_EQ(Host->GetMainScene(), nullptr);
		ASSERT_EQ(Host->GetWorldContexts().size(), 1u);
		EXPECT_EQ(Host->GetWorldContexts().front().World(), Destination);
		EXPECT_EQ(Renderer.DestroyedScenes, Released + 1);
	};
	ASSERT_TRUE(Host->OpenLevel({.Path = Path, .GameMode = nullptr}));
	Progress = FinishTravel();
	ASSERT_TRUE(Progress);
	ASSERT_EQ(Progress->Phase, EMapChangePhase::Committed) << Progress->Diagnostic;
	EXPECT_EQ(Created, 1);
	EXPECT_EQ(Host->GetWorld(), Destination);
	EXPECT_EQ(Renderer.DestroyedScenes, Released + 1);
	Renderer.BeforeCreateScene = {};
	EXPECT_TRUE(Host->GetWorld()->HasBegunPlay());
	EXPECT_EQ(Host->GetWorld()->GetGameMode(), nullptr);
	EXPECT_FALSE(Host->GetWorld()->IsPaused());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Departing.IsValid());

	// Failure after retirement cannot fall back to the paused world.
	Host->GetWorld()->SetPaused(true);
	Renderer.BeforeCreateScene = [] { throw std::runtime_error("Injected travel scene failure"); };
	ASSERT_TRUE(Host->OpenLevel({.Path = Path, .GameMode = nullptr}));
	Progress = FinishTravel();
	ASSERT_TRUE(Progress);
	EXPECT_EQ(Progress->Phase, EMapChangePhase::Failed);
	EXPECT_NE(Progress->Diagnostic.find("Injected travel scene failure"), std::string::npos) << Progress->Diagnostic;
	EXPECT_EQ(Host->GetWorld(), nullptr);
	EXPECT_EQ(Host->GetMainScene(), nullptr);
	EXPECT_TRUE(Host->GetWorldContexts().empty());
	Renderer.BeforeCreateScene = {};
	ASSERT_TRUE(Host->OpenLevel({.Path = Path, .GameMode = nullptr, .bStartPlay = true}));
	Progress = FinishTravel();
	ASSERT_TRUE(Progress);
	ASSERT_EQ(Progress->Phase, EMapChangePhase::Committed) << Progress->Diagnostic;
	EXPECT_FALSE(Host->GetWorld()->IsPaused());
	EXPECT_EQ(Host->GetWorldContexts().size(), 1u);
	UnsavedSource.Reset();
	Host->PreExit();
	auto* Retired = Host.Get(); Host.Reset(); MarkObjectHierarchyAsGarbage(Retired);
	CollectGarbage(EObjectFlags::Standalone);
	const auto Unloaded = Testing::EnsurePackageNotResident(Map, EAssetPackageUnloadPolicy::DiscardUnsaved);
	EXPECT_TRUE(Unloaded) << Unloaded.error();
}

TEST(FWorldTests, CookedTravelStreamsRequiredMapWithoutAuthoredFiles)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("CookedMapTravel");
	std::filesystem::create_directories(Root / "Content");
	const std::array Definitions{FMountPoint{.VirtualRoot = "/MapTravel/", .Owner = EMountOwner::Test,
		.Root = Root / "Content", .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid());
	FPackagePath Map, Room;
	ASSERT_TRUE(FPackagePath::TryCreate("/MapTravel/Destination", Map));
	ASSERT_TRUE(FPackagePath::TryCreate("/MapTravel/Room", Room));
	DWorld* Source = nullptr;
	DWorld* Child = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Map, Source));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Room, Child));
	ASSERT_TRUE(Child->GetPersistentLevel()->SpawnActor<APlayerStart>("Start"));
	auto* Entry = NewObject<DLevelStreaming>(Source, "Required");
	ASSERT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Room))));
	ASSERT_TRUE(Entry->SetInitialTarget(ELevelPlacementTarget::VisibleAtStartup));
	ASSERT_TRUE(Source->AddStreamingLevel(Entry));
	ASSERT_TRUE(SavePackage(Child->GetPackage()));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(Child->GetPackage()));
	ASSERT_TRUE(Cook.AddPackage(Source->GetPackage()));
	const auto Published = Durin::Testing::PublishCookFixture(Cook, Root / "Staged");
	ASSERT_TRUE(Published);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Map));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Room));
	std::filesystem::rename(Root / "Content", Root / "HiddenContent");
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Root / "Staged"));
	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	auto Travel = [&](FSoftObjectPath Path)
	{
		ASSERT_TRUE(Host->OpenLevel({.Path = Path, .GameMode = AGameMode::StaticClass()}));
		if (Host->GetWorld())
		{
			TWeakObjectPtr<DWorld> Departing(Host->GetWorld());
			FMapChangeTestAccess::Tick(*Host);
			ASSERT_TRUE(Private::IsFullPurgeRequested());
			ASSERT_EQ(Host->GetWorld(), nullptr);
			// A deferred frame-end collection must hold back the replacement request.
			FMapChangeTestAccess::Tick(*Host);
			ProcessAsyncLoading();
			EXPECT_TRUE(Host->IsPreparingMapChange());
			ConfigureIncrementalPurge(true, 0.0, true);
			CollectGarbage(EObjectFlags::NoFlags, Private::IsFullPurgeRequested());
			ConfigureIncrementalPurge(false, 0.0, true);
			EXPECT_FALSE(IsIncrementalPurgePending());
			EXPECT_FALSE(Departing.IsValid());
			EXPECT_EQ(FindResidentPackage(Map), nullptr);
		}
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (Host->IsPreparingMapChange() && std::chrono::steady_clock::now() < Deadline)
		{
			ProcessAsyncLoading();
			FMapChangeTestAccess::Tick(*Host);
			std::this_thread::yield();
		}
		const auto Progress = Host->GetMapChangeProgress();
		ASSERT_TRUE(Progress);
		ASSERT_EQ(Progress->Phase, EMapChangePhase::Committed) << Progress->Diagnostic;
		ASSERT_NE(FindResidentPackage(Map), nullptr);
		ASSERT_TRUE(Host->GetWorld() && Host->GetWorld()->HasBegunPlay());
		EXPECT_FALSE(Host->GetWorld()->IsPaused());
		EXPECT_EQ(Host->GetWorldContexts().size(), 1u);
		ASSERT_EQ(Host->GetWorld()->GetStreamingLevels().size(), 1u);
		EXPECT_TRUE(Host->GetWorld()->GetStreamingLevels().front()->IsLevelVisible());
	};
	ASSERT_NO_FATAL_FAILURE(Travel(FSoftObjectPath(Map)));
	Host->GetWorld()->SetPaused(true);
	ASSERT_NO_FATAL_FAILURE(Travel(Testing::MakePackageLeafAssetObjectPathForTests(Map)));
	ASSERT_NO_FATAL_FAILURE(Travel(FSoftObjectPath(Map)));
	Host->PreExit();
}

TEST(FWorldTests, TravelPreparesOnlyRequiredPlacementsOnThePublishedWorld)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("StartupTravel");
	const std::array MountDefinitions{FMountPoint{.VirtualRoot = "/StartupTravel/", .Owner = EMountOwner::Test, .Root = Root}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FPackagePath Map, RoomPath, Missing;
	ASSERT_TRUE(FPackagePath::TryCreate("/StartupTravel/Destination", Map));
	ASSERT_TRUE(FPackagePath::TryCreate("/StartupTravel/Room", RoomPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/StartupTravel/Missing", Missing));
	DWorld* Source = nullptr;
	DWorld* Room = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Map, Source));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(RoomPath, Room));
	TStrongObjectPtr<DWorld> UnsavedSource(Source), UnsavedRoom(Room);
	ASSERT_NE(Room->GetPersistentLevel()->SpawnActor<APlayerStart>("OnlyStart"), nullptr);
	auto* Required = NewObject<DLevelStreaming>(Source, "Required");
	ASSERT_TRUE(Required->SetWorldAsset(TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Missing))));
	ASSERT_TRUE(Required->SetInitialTarget(ELevelPlacementTarget::VisibleAtStartup));
	ASSERT_TRUE(Source->AddStreamingLevel(Required));
	auto* Ordinary = NewObject<DLevelStreaming>(Source, "Ordinary");
	ASSERT_TRUE(Ordinary->SetWorldAsset(Required->GetWorldAsset()));
	ASSERT_TRUE(Ordinary->SetInitialTarget(ELevelPlacementTarget::Visible));
	ASSERT_TRUE(Source->AddStreamingLevel(Ordinary));

	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	auto* Previous = CreateWorld(Host.Get());
	Host->SetWorld(Previous);
	ASSERT_TRUE(Previous->TryStartPlay());
	TWeakObjectPtr<DWorld> DepartingWorld(Previous);
	auto Travel = [&](bool bWithdraw) {
		EXPECT_TRUE(Host->OpenLevel({.Path = Testing::MakePackageLeafAssetObjectPathForTests(Map), .GameMode = AGameMode::StaticClass()}));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (Host->IsPreparingMapChange() && std::chrono::steady_clock::now() < Deadline)
		{
			ProcessAsyncLoading();
			TickTravelFrame(*Host);
			if (Host->GetMapChangeProgress()->Phase == EMapChangePhase::PreparingLevels)
			{
				auto* Current = Host->GetWorld();
				EXPECT_NE(Current, nullptr);
				EXPECT_FALSE(DepartingWorld.IsValid());
				EXPECT_FALSE(Current->HasBegunPlay());
				EXPECT_EQ(Host->GetWorldContexts().size(), 1u);
				Host->CancelPendingMapChange();
				Host->Tick(0.01f, false);
				EXPECT_EQ(Current->GetStreamingLevels()[1]->GetCurrentState(), DLevelStreaming::ECurrentState::Unloaded);
				Current->LevelStreamingActorsUpdateTimeLimit = 0;
				if (bWithdraw) Current->GetStreamingLevels().front()->SetShouldBeVisible(false);
			}
			std::this_thread::yield();
		}
		return *Host->GetMapChangeProgress();
	};
	const auto Failed = Travel(false);
	ASSERT_EQ(Failed.Phase, EMapChangePhase::Failed);
	EXPECT_NE(Failed.Diagnostic.find("/StartupTravel/Missing"), std::string::npos) << Failed.Diagnostic;
	EXPECT_EQ(Host->GetWorld(), nullptr);
	EXPECT_EQ(Host->GetMainScene(), nullptr);
	EXPECT_TRUE(Host->GetWorldContexts().empty());
	ASSERT_TRUE(Required->SetWorldAsset(TSoftObjectPtr<DWorld>(Room)));
	ASSERT_EQ(Travel(true).Phase, EMapChangePhase::Failed);
	EXPECT_EQ(Host->GetWorld(), nullptr);
	EXPECT_TRUE(Host->GetWorldContexts().empty());
	const auto Started = Travel(false);
	ASSERT_EQ(Started.Phase, EMapChangePhase::Committed) << Started.Diagnostic;
	auto* Play = Host->GetWorld();
	ASSERT_TRUE(Play && Play->HasBegunPlay());
	ASSERT_NE(Play->GetGameMode(), nullptr);
	const auto& Entries = Play->GetStreamingLevels();
	ASSERT_EQ(Entries.size(), 2u);
	EXPECT_TRUE(Entries[0]->IsLevelVisible());
	EXPECT_EQ(Entries[1]->GetCurrentState(), DLevelStreaming::ECurrentState::Unloaded);
	ASSERT_EQ(Play->LevelStreamingActorsUpdateTimeLimit, 0);
	Entries[0]->SetShouldBeLoaded(false);
	Play->Tick({});
	EXPECT_TRUE(Entries[0]->IsLevelVisible());
	Host->Tick(0.01f, false);
	EXPECT_FALSE(Entries[0]->IsLevelLoaded());
	UnsavedSource.Reset();
	UnsavedRoom.Reset();
	Host->PreExit();
	auto* Retired = Host.Get(); Host.Reset(); MarkObjectHierarchyAsGarbage(Retired);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Map, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(RoomPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FWorldTests, TravelPublishesBetweenDepartingEndPlayAndDestinationBeginPlay)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("MapChangeWorldQueries");
	const std::array MountDefinitions{FMountPoint{.VirtualRoot = "/MapChangeWorldQueries/", .Owner = EMountOwner::Test, .Root = Root}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MapChangeWorldQueries/Map", Path));
	DWorld* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	ASSERT_NE(Source->GetPersistentLevel()->SpawnActor<FMapChangeQueryActor>("Observer"), nullptr);
	TStrongObjectPtr<DWorld> UnsavedSource(Source);
	ASSERT_NE(Source->GetPersistentLevel()->SpawnActor<APointLightActor>("RegistrationProbe"), nullptr);
	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	auto* Previous = CreateWorld(Host.Get());
	Host->SetWorld(Previous);
	auto* Departing = Previous->SpawnActor<FMapChangeQueryActor>("Departing");
	TWeakObjectPtr<DWorld> DepartingWorld(Previous);
	ASSERT_NE(Departing, nullptr);
	EXPECT_TRUE(Previous->TryStartPlay());
	struct FResetCallbacks
	{
		~FResetCallbacks() { FMapChangeQueryActor::OnBegin = {}; FMapChangeQueryActor::OnEnd = {}; }
	} ResetCallbacks;

	// Retry the same map after cancellation to exercise a fresh candidate.
	for (const bool bCancel : {true, false})
	{
		TWeakObjectPtr<AActor> Observer;
		TWeakObjectPtr<DWorld> Candidate;
		int Begins = 0, Departures = 0, Registrations = 0, Completions = 0;
		Renderer.OnRegisterLight = [&] {
			++Registrations;
			EXPECT_EQ(Departures, 1);
			ASSERT_NE(Host->GetWorld(), nullptr);
			EXPECT_FALSE(Host->GetWorld()->HasBegunPlay());
			EXPECT_NE(Host->GetWorld()->FindActorByName("RegistrationProbe"), nullptr);
			EXPECT_NE(Host->GetWorldContextFromWorld(Host->GetWorld()), nullptr);
			EXPECT_FALSE(DepartingWorld.IsValid());
			EXPECT_EQ(Host->GetWorldContexts().size(), 1u);
			Host->CancelPendingMapChange();
		};
		FMapChangeQueryActor::OnEnd = [&](AActor& Actor) {
			if (&Actor != Departing) return;
			++Departures;
			EXPECT_EQ(Begins, 0);
			EXPECT_EQ(Actor.GetLevel()->GetWorld(), Previous);
			EXPECT_EQ(Host->GetWorld(), Previous);
			Host->CancelPendingMapChange();
		};
		FMapChangeQueryActor::OnBegin = [&](AActor& Actor) {
			++Begins;
			Observer = &Actor;
			ASSERT_NE(Actor.GetLevel(), nullptr);
			Candidate = Actor.GetLevel()->GetWorld();
			ASSERT_TRUE(Candidate.IsValid());
			EXPECT_NE(Candidate.Get(), Source);
			EXPECT_FALSE(DepartingWorld.IsValid());
			EXPECT_EQ(Departures, 1);
			EXPECT_EQ(Host->GetWorld(), Candidate.Get());
			EXPECT_NE(Host->GetWorldContextFromWorld(Candidate.Get()), nullptr);
			EXPECT_EQ(Host->GetWorldContexts().size(), 1u);
			Host->CancelPendingMapChange();
		};
		ASSERT_TRUE(Host->OpenLevel({.Path = Testing::MakePackageLeafAssetObjectPathForTests(Path), .GameMode = nullptr,
			.OnComplete = [&](const FMapChangeProgress& Progress) {
				++Completions;
				EXPECT_EQ(Begins, bCancel ? 0 : 1);
				EXPECT_EQ(Progress.Phase, bCancel ? EMapChangePhase::Canceled : EMapChangePhase::Committed) << Progress.Diagnostic;
				EXPECT_FALSE(Host->IsPreparingMapChange());
				ASSERT_EQ(Host->GetWorldContexts().size(), 1u);
				EXPECT_EQ(Host->GetWorldContexts().front().World(), Host->GetWorld());
				if (bCancel)
				{
					EXPECT_EQ(Host->GetWorld(), Previous);
					EXPECT_TRUE(Previous->HasBegunPlay());
					EXPECT_FALSE(Candidate.IsValid());
					EXPECT_FALSE(Observer.IsValid());
				}
				else
				{
					ASSERT_TRUE(Observer.IsValid());
					EXPECT_EQ(Observer.Get()->GetLevel()->GetWorld(), Host->GetWorld());
					EXPECT_EQ(Host->GetWorld(), Candidate.Get());
					EXPECT_TRUE(Host->GetWorld()->HasBegunPlay());
				}
			}}));
		if (bCancel)
		{
			EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Preflight);
			EXPECT_EQ(Host->GetWorld(), Previous);
			Host->CancelPendingMapChange();
		}
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (Host->IsPreparingMapChange() && std::chrono::steady_clock::now() < Deadline)
		{
			ProcessAsyncLoading();
			TickTravelFrame(*Host);
			std::this_thread::yield();
		}
		ASSERT_EQ(Completions, 1);
		EXPECT_EQ(Departures, bCancel ? 0 : 1);
		EXPECT_EQ(Registrations, bCancel ? 0 : 1);
		Renderer.OnRegisterLight = {};
		FMapChangeQueryActor::OnBegin = {};
		FMapChangeQueryActor::OnEnd = {};
	}
	UnsavedSource.Reset();
	Host->PreExit();
	auto* Retired = Host.Get(); Host.Reset(); MarkObjectHierarchyAsGarbage(Retired);
	CollectGarbage(EObjectFlags::Standalone);
	const auto Unloaded = Testing::EnsurePackageNotResident(Path, EAssetPackageUnloadPolicy::DiscardUnsaved);
	EXPECT_TRUE(Unloaded) << Unloaded.error();
}

TEST(FWorldTests, MapChangeCommitsWithoutAViewportOrWaitingForComponentPSOs)
{
	using namespace Durin;
	const auto Root = Testing::GetTestWorkDirectory() / "MapChangeWithoutView";
	std::filesystem::create_directories(Root);
	const std::array MountDefinitions{FMountPoint{.VirtualRoot = "/MapChangeWithoutView/", .Owner = EMountOwner::Test,
		.Root = Root}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FPackagePath PackagePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/MapChangeWithoutView/Candidate", PackagePath));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(PackagePath, Map));
	auto* Level = Map->GetPersistentLevel();
	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	Durin::Testing::FEngineTestEnvironment EngineEnv(Host.Get());
	auto* Previous = CreateWorld(Host.Get(), EWorldType::Editor);
	Host->SetWorld(Previous);
	int Completions = 0;
	auto* Actor = Level->SpawnActor<AStaticMeshActor>("DeferredPSOActor");
	TWeakObjectPtr<DWorld> DepartingWorld(Previous);
	TStrongObjectPtr<DWorld> UnsavedSource(Map);
	ASSERT_NE(Actor, nullptr);
	auto* Component = Actor->GetStaticMeshComponent();
	auto* Mesh = NewObject<DStaticMesh>(Host.Get(), "UnpreparedMesh");
	Component->SetStaticMesh(Mesh);
	const auto Request = FMaterialPSOPrecacheRequestID::Rejected("Required pipeline failed");
	Component->SetMaterialPSOPrecacheData({Request});
	ASSERT_TRUE(Host->OpenLevel({.Path = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath),
		.OnComplete = [&](const FMapChangeProgress& Progress) {
			++Completions;
			EXPECT_EQ(Progress.Phase, EMapChangePhase::Committed) << Progress.Diagnostic;
		}}));
	FMapChangeTestAccess::Tick(*Host);
	ASSERT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::LoadingAssets);
	EXPECT_EQ(Host->GetWorld(), nullptr);
	EXPECT_TRUE(Host->GetWorldContexts().empty());
	Host->CancelPendingMapChange();
	for (int Frame = 0; Frame < 12 && Completions == 0; ++Frame)
	{
		TickTravelFrame(*Host);
		ProcessAsyncLoading();
	}
	EXPECT_EQ(Completions, 1);
	EXPECT_FALSE(Host->IsPreparingMapChange());
	EXPECT_FALSE(DepartingWorld.IsValid());
	EXPECT_NE(Host->GetWorld(), Map);
	EXPECT_NE(Host->GetWorld()->GetCurrentLevel(), Level);
	EXPECT_EQ(Host->GetWorld()->GetPersistentLevel(), Host->GetWorld()->GetCurrentLevel());
	EXPECT_EQ(Mesh->GetRenderData(), nullptr); // Resource readiness does not gate commit.
	EXPECT_FALSE(Component->IsPSOPrecacheReadyForProxyCreation());
	EXPECT_EQ(Request.GetDiagnostic(), "Required pipeline failed");
	EXPECT_EQ(Renderer.RenderCalls, 0);
	UnsavedSource.Reset();
	Host->PreExit();
	auto* Retired = Host.Get(); Host.Reset(); MarkObjectHierarchyAsGarbage(Retired); CollectGarbage(Durin::EObjectFlags::Standalone);
	const auto Unloaded = Durin::Testing::EnsurePackageNotResident(PackagePath, EAssetPackageUnloadPolicy::DiscardUnsaved);
	EXPECT_TRUE(Unloaded) << Unloaded.error();
}

TEST(FWorldTests, PackageMapChangeFollowsRedirectAndKeepsSourceWorldAcrossCollection)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("PackageMapChange");
	const std::array Definitions{FMountPoint{.VirtualRoot = "/PackageMapChange/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FPackagePath MapPath, AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/PackageMapChange/Map", MapPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/PackageMapChange/OldMap", AliasPath));
	auto* Package = CreatePackage(MapPath);
	ASSERT_NE(Package, nullptr);
	Package->MarkAsNewlyCreated();
	const FName WorldName("WorldWithDifferentName");
	auto* Source = NewObject<DWorld>(Package, WorldName, EObjectFlags::Public);
	ASSERT_NE(Source, nullptr);
	ASSERT_NE(Source->GetPersistentLevel(), nullptr);
	ASSERT_TRUE(SavePackage(Package));
	auto* Alias = CreatePackage(AliasPath);
	ASSERT_NE(Alias, nullptr);
	Alias->MarkAsNewlyCreated();
	auto* Redirector = NewObject<DAssetRedirector>(Alias, "OldMap", EObjectFlags::Public);
	ASSERT_NE(Redirector, nullptr);
	Redirector->SetDestinationObject(Source);
	ASSERT_TRUE(SavePackage(Alias));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(AliasPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(MapPath));
	TStrongObjectPtr<DAssetManager> Manager(NewObject<DAssetManager>());
	ASSERT_TRUE(Manager->StartInitialLoading());
	FTopLevelAssetPath WorldPath;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(MapPath, WorldName.ToString(), WorldPath));
	ASSERT_TRUE(Manager->GetPrimaryAssetIdForPath(WorldPath).IsValid());

	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	FMapChangeTestAccess::SetAssetManager(*Host, Manager.Get());
	Host->SetWorld(CreateWorld(Host.Get(), EWorldType::Editor));
	ASSERT_TRUE(Host->OpenLevel(FSoftObjectPath(AliasPath)));
	EXPECT_EQ(FindResidentPackage(MapPath), nullptr);
	TickTravelFrame(*Host);
	FMapChangeTestAccess::Tick(*Host);
	ASSERT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::LoadingAssets) << Host->GetMapChangeProgress()->Diagnostic;
	EXPECT_EQ(Host->GetWorld(), nullptr);
	EXPECT_EQ(Host->GetMainScene(), nullptr);
	EXPECT_TRUE(Host->GetWorldContexts().empty());
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!FindResidentPackage(AliasPath) && std::chrono::steady_clock::now() < Deadline)
	{
		ProcessAsyncLoading(10, 100);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_NE(FindResidentPackage(AliasPath), nullptr);
	auto* LoadedPackage = FindResidentPackage(MapPath);
	ASSERT_NE(LoadedPackage, nullptr);
	TWeakObjectPtr<DWorld> LoadedSource(Cast<DWorld>(LoadedPackage->FindTopLevelAsset(WorldName)));
	ASSERT_TRUE(LoadedSource.IsValid());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(LoadedSource.IsValid());
	FMapChangeTestAccess::Tick(*Host);
	EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::LoadingAssets);
	while (Host->IsPreparingMapChange() && std::chrono::steady_clock::now() < Deadline)
	{
		ProcessAsyncLoading(10, 100);
		FMapChangeTestAccess::Tick(*Host);
	}
	ASSERT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Committed) << Host->GetMapChangeProgress()->Diagnostic;
	ASSERT_NE(Host->GetWorld()->GetPersistentLevel(), nullptr);
	EXPECT_NE(Host->GetWorld(), LoadedSource.Get());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(LoadedSource.IsValid());

	Host->PreExit();
	MarkObjectHierarchyAsGarbage(Host.Get());
	Host.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(LoadedSource.IsValid());
}

TEST(FWorldTests, PackageMapChangeRejectsWorldWithoutPersistentLevel)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("PackageMapWithoutLevel");
	const std::array Definitions{FMountPoint{.VirtualRoot = "/PackageMapWithoutLevel/", .Owner = EMountOwner::Test,
		.Root = Root}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/PackageMapWithoutLevel/Candidate", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Source = NewObject<DWorld>(Package, "Candidate", EObjectFlags::Public);
	ASSERT_NE(Source, nullptr);
	auto* PersistentLevel = static_cast<FObjectProperty*>(DWorld::StaticClass()->FindPropertyByName("PersistentLevel"));
	ASSERT_NE(PersistentLevel, nullptr);
	PersistentLevel->SetObjectPropertyValue(Source, nullptr);
	ASSERT_EQ(Source->GetPersistentLevel(), nullptr);

	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	auto* Previous = CreateWorld(Host.Get(), EWorldType::Editor);
	Host->SetWorld(Previous);
	ASSERT_TRUE(Host->OpenLevel(FSoftObjectPath(Path)));
	for (int Frame = 0; Frame < 12 && Host->IsPreparingMapChange(); ++Frame)
	{
		FMapChangeTestAccess::Tick(*Host);
		ProcessAsyncLoading(10, 100);
	}
	ASSERT_FALSE(Host->IsPreparingMapChange());
	EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Failed);
	EXPECT_NE(Host->GetMapChangeProgress()->Diagnostic.find("PersistentLevel"), std::string::npos);
	EXPECT_EQ(Host->GetWorld(), Previous);

	Host->PreExit();
	MarkObjectHierarchyAsGarbage(Host.Get());
	Host.Reset();
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, PrimaryMapPreloadTransfersRetentionToTheWorld)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("PrimaryMapPreload");
	const std::array Definitions{FMountPoint{.VirtualRoot = "/PrimaryMapPreload/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	FPackagePath PackagePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/PrimaryMapPreload/Candidate", PackagePath));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(PackagePath, Map));
	auto* Level = Map->GetPersistentLevel();
	auto Saved = SavePackageDetailed(Level->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	ASSERT_TRUE(RefreshAssetRegistry());
	TStrongObjectPtr<DAssetManager> Manager(NewObject<DAssetManager>());
	ASSERT_TRUE(Manager->StartInitialLoading());
	const auto Primary = Map->GetPrimaryAssetId();
	auto Managed = Manager->LoadPrimaryAsset(Primary);
	const auto LoadDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!Managed->IsComplete() && std::chrono::steady_clock::now() < LoadDeadline)
	{
		ProcessAsyncLoading(10, 100);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(Managed->HasLoadCompleted()); ASSERT_FALSE(Managed->HasError()); Managed.reset();
	auto Preload = Manager->PreloadPrimaryAssets(std::span(&Primary, 1));
	ASSERT_NE(Preload, nullptr);
	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	Durin::Testing::FEngineTestEnvironment EngineEnv(Host.Get());
	Host->SetWorld(CreateWorld(Host.Get(), EWorldType::Editor));
	ASSERT_TRUE(Host->OpenLevel({.Path = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath), .Preload = Preload}));
	FMapChangeTestAccess::Tick(*Host);
	ASSERT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Preflight);
	Host->CancelPendingMapChange();
	FMapChangeTestAccess::Tick(*Host);
	EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Canceled);
	EXPECT_FALSE(Preload->WasCanceled());
	EXPECT_NE(Host->GetWorld(), nullptr);

	int Completions = 0;
	ASSERT_TRUE(Host->OpenLevel({.Path = Testing::MakePackageLeafAssetObjectPathForTests(PackagePath), .Preload = Preload,
		.OnComplete = [&](const FMapChangeProgress& Progress) {
			++Completions;
			EXPECT_EQ(Progress.Phase, EMapChangePhase::Committed) << Progress.Diagnostic;
			EXPECT_EQ(Manager->GetPrimaryAssetObject(Primary), Map);
		}}));
	Preload.reset();
	FMapChangeTestAccess::Tick(*Host);
	EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Preflight);
	EXPECT_NE(Host->GetWorld(), nullptr);
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (Completions == 0 && std::chrono::steady_clock::now() < Deadline)
	{
		ProcessAsyncLoading(10, 100); TickTravelFrame(*Host);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(Completions, 1);
	EXPECT_EQ(Manager->GetPrimaryAssetObject(Primary), Map);
	ASSERT_TRUE(Manager->UnloadPrimaryAsset(Primary));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_NE(Host->GetWorld(), nullptr);
	EXPECT_NE(Host->GetWorld(), Map);
	EXPECT_NE(Host->GetWorld()->GetCurrentLevel(), Level);
	EXPECT_EQ(Host->GetWorld()->GetPersistentLevel(), Host->GetWorld()->GetCurrentLevel());
	TWeakObjectPtr<DWorld> FirstVisit(Host->GetWorld());
	ASSERT_NE(FirstVisit.Get()->SpawnActor<AActor>("FirstVisitOnly"), nullptr);
	EXPECT_EQ(Level->FindActorByName("FirstVisitOnly"), nullptr);
	FPackagePath OtherPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/PrimaryMapPreload/Other", OtherPath));
	DWorld* OtherMap = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPath, OtherMap));
	ASSERT_NE(OtherMap->GetPersistentLevel()->SpawnActor<AActor>("OtherMapOnly"), nullptr);
	ASSERT_TRUE(SavePackage(OtherMap->GetPackage()));
	for (const auto& Destination : {PackagePath, OtherPath, PackagePath})
	{
		ASSERT_TRUE(Host->OpenLevel(Testing::MakePackageLeafAssetObjectPathForTests(Destination)));
		const auto TravelDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (Host->IsPreparingMapChange() && std::chrono::steady_clock::now() < TravelDeadline)
		{
			ProcessAsyncLoading(10, 100);
			TickTravelFrame(*Host);
		}
		ASSERT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Committed);
		EXPECT_FALSE(FirstVisit.IsValid());
		EXPECT_EQ(Host->GetWorld()->FindActorByName("FirstVisitOnly"), nullptr);
		EXPECT_EQ(Host->GetWorld()->FindActorByName("OtherMapOnly") != nullptr, Destination == OtherPath);
	}
	Host->PreExit(); Manager->Shutdown();
	auto* Retired = Host.Get(); Host.Reset(); MarkObjectHierarchyAsGarbage(Retired); CollectGarbage(Durin::EObjectFlags::Standalone);
	if (FindResidentPackage(PackagePath)) EXPECT_TRUE(UnloadPackage(PackagePath));
}

TEST(FWorldTests, TravelValidatesBeforeRetirementAndShutdownReleasesPendingLoad)
{
	using namespace Durin;
	const std::array Definitions{FMountPoint{.VirtualRoot = "/ShutdownTravel/", .Owner = EMountOwner::Test,
		.Root = Testing::CreateTestFixtureDirectory("ShutdownTravel"), .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid());
	FPackagePath Map, Missing;
	ASSERT_TRUE(FPackagePath::TryCreate("/ShutdownTravel/Map", Map));
	ASSERT_TRUE(FPackagePath::TryCreate("/ShutdownTravel/Missing", Missing));
	DWorld* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Map, Source));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Map));
	FPreviewLifecycleRenderer Renderer;
	TStrongObjectPtr<DEngine> Host(NewObject<DEngine>());
	FMapChangeTestAccess::SetRenderer(*Host, Renderer);
	auto* Previous = CreateWorld(Host.Get());
	Host->SetWorld(Previous);
	ASSERT_TRUE(Previous->TryStartPlay());
	for (const auto& Request : {FMapChangeRequest{.Path = FSoftObjectPath(Missing)},
		FMapChangeRequest{.Path = FSoftObjectPath(Map), .GameMode = AActor::StaticClass()}})
	{
		ASSERT_TRUE(Host->OpenLevel(Request));
		FMapChangeTestAccess::Tick(*Host);
		EXPECT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::Failed);
		EXPECT_EQ(Host->GetWorld(), Previous);
		EXPECT_TRUE(Previous->HasBegunPlay());
		EXPECT_EQ(FindResidentPackage(Map), nullptr);
	}

	TWeakObjectPtr<DWorld> Departing(Previous);
	int Completions = 0;
	ASSERT_TRUE(Host->OpenLevel({.Path = FSoftObjectPath(Map),
		.OnComplete = [&](const FMapChangeProgress&) { ++Completions; }}));
	FMapChangeTestAccess::Tick(*Host);
	ASSERT_EQ(Host->GetMapChangeProgress()->Phase, EMapChangePhase::LoadingAssets) << Host->GetMapChangeProgress()->Diagnostic;
	EXPECT_EQ(Host->GetWorld(), nullptr);
	EXPECT_TRUE(IsGarbageCollectionRequested());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Departing.IsValid());
	Host->PreExit();
	EXPECT_FALSE(Host->IsPreparingMapChange());
	ProcessAsyncLoading();
	FMapChangeTestAccess::Tick(*Host);
	EXPECT_EQ(Completions, 0);
	EXPECT_TRUE(Host->GetWorldContexts().empty());
	auto* Retired = Host.Get(); Host.Reset(); MarkObjectHierarchyAsGarbage(Retired);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, ResourceQueriesDoNotStartPreparationAndTextureFailureStaysOnOwner)
{
	using namespace Durin;
	TStrongObjectPtr<DStaticMesh> Mesh(NewObject<DStaticMesh>(Durin::GetTransientPackage(), "UnpreparedMesh"));
	EXPECT_EQ(Mesh->GetRenderData(), nullptr);
	EXPECT_EQ(Mesh->GetRenderDataLoadError().Code, ECookedMeshLoadError::None);
	TStrongObjectPtr<DTexture2D> Texture(NewObject<DTexture2D>());
	EXPECT_EQ(Texture->GetResource(), nullptr);
	EXPECT_FALSE(Texture->HasPendingRenderResourceInitialization());
	Texture->UpdateResource();
	EXPECT_EQ(Texture->GetResource(), nullptr);
	auto* RetiredMesh = Mesh.Get(); auto* RetiredTexture = Texture.Get();
	Mesh.Reset(); Texture.Reset(); MarkObjectHierarchyAsGarbage(RetiredMesh); MarkObjectHierarchyAsGarbage(RetiredTexture); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, ComponentProxyGatePreservesRequiredFailureAndHonorsProxyStrategy)
{
	using namespace Durin;
	FPreviewLifecycleRenderer Renderer;
	FPreviewLifecycleEngine Host(Renderer);
	Durin::Testing::FEngineTestEnvironment EngineEnv(&Host);
	auto* World = CreateWorld(&Host, EWorldType::Editor);
	Host.SetWorld(World);
	auto* Actor = World->SpawnActor<AStaticMeshActor>("PSOReadinessActor");
	auto* Component = Actor->GetStaticMeshComponent();
	Component->SetMaterialPSOPrecacheData({FMaterialPSOPrecacheRequestID::Rejected("Required pipeline failed")});
	EXPECT_FALSE(Component->IsPSOPrecacheReadyForProxyCreation());
	EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs()[0].GetDiagnostic(), "Required pipeline failed");
	Component->SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy::AlwaysCreate);
	EXPECT_TRUE(Component->IsPSOPrecacheReadyForProxyCreation());
	Host.PreExit(); Host.SetWorld(nullptr); MarkObjectHierarchyAsGarbage(World); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, AutomaticComponentPSOPolicyUsesHostInsteadOfWorldOrBuildCapabilities)
{
	using namespace Durin;
	Tests::FScopedComponentPSOPrecacheMode Mode(EComponentPSOPrecacheMode::Automatic);
	FPreviewLifecycleRenderer Renderer;
	FPreviewLifecycleEngine GameHost(Renderer);
	class FEditorHost final : public FPreviewLifecycleEngine
	{
	public:
		using FPreviewLifecycleEngine::FPreviewLifecycleEngine;
		auto GetInitialWorldType() const -> EWorldType override { return EWorldType::Editor; }
	} EditorHost(Renderer);
	Durin::Testing::FEngineTestEnvironment EngineEnv(nullptr);
	EXPECT_EQ(IsComponentPSOPrecachingEnabled(), !DURIN_WITH_EDITOR);
	EngineEnv.SetEngine(&GameHost);
	EXPECT_TRUE(IsComponentPSOPrecachingEnabled());
	EngineEnv.SetEngine(&EditorHost);
	for (const auto Type : {EWorldType::Editor, EWorldType::EditorPreview, EWorldType::PIE, EWorldType::Game})
	{
		auto* World = CreateWorld(&EditorHost, Type);
		EditorHost.SetWorld(World);
		EXPECT_FALSE(IsComponentPSOPrecachingEnabled());
		auto* Actor = World->SpawnActor<AStaticMeshActor>();
		auto* Component = Actor->GetStaticMeshComponent();
		Component->PostLoad();
		Component->PrecachePSOs();
		EXPECT_TRUE(Component->IsPSOPrecacheReadyForProxyCreation());
		EXPECT_FALSE(Component->IsPSOPrecaching());
		EXPECT_FALSE(Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
		SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode::Enabled);
		EXPECT_TRUE(IsComponentPSOPrecachingEnabled());
		SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode::Automatic);
		EditorHost.SetWorld(nullptr);
		MarkObjectHierarchyAsGarbage(World); CollectGarbage(Durin::EObjectFlags::Standalone);
	}
	EngineEnv.SetEngine(&GameHost);
	SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode::Disabled);
	EXPECT_FALSE(IsComponentPSOPrecachingEnabled());
}

TEST(FWorldTests, DisabledComponentPSOPolicyReleasesFailedObserversWithoutCancelingSharedWork)
{
	using namespace Durin;
	Tests::FScopedComponentPSOPrecacheMode Mode(EComponentPSOPrecacheMode::Disabled);
	TStrongObjectPtr<DStaticMeshComponent> Component(NewObject<DStaticMeshComponent>());
	auto Request = FMaterialPSOPrecacheRequestID::Rejected("Required pipeline failed");
	Component->SetMaterialPSOPrecacheData({Request});
	EXPECT_TRUE(Component->IsPSOPrecacheReadyForProxyCreation());
	EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().empty());
	EXPECT_FALSE(Component->CheckPSOPrecachingAndBoostPriority());
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_EQ(Request.GetDiagnostic(), "Required pipeline failed");
	auto* Retired = Component.Get(); Component.Reset(); MarkObjectHierarchyAsGarbage(Retired); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldStreamingTests, PartitionSourcesUseEyesUnlessCameraIsRequested)
{
	using namespace Durin;
	FModuleManager::Get().LoadModuleChecked("Engine");
	TStrongObjectPtr<DWorld> Host(CreateWorld(nullptr, EWorldType::PIE));
	auto* Partition = Host->CreateWorldPartition();
	auto* Grid = Cast<DRuntimePartitionGrid>(Partition->GetRuntimePartition());
	ASSERT_NE(Grid, nullptr);
	EXPECT_EQ(Grid->GridOrigin, FVector3(0.));
	EXPECT_TRUE(Grid->bIs2D);
	EXPECT_EQ(Grid->LoadingRange, 80.);
	EXPECT_FALSE(Partition->bShowPlayCellBounds);
	ASSERT_TRUE(Host->SpawnActor<APlayerStart>());
	ASSERT_TRUE(Host->TryStartPlay(AGameMode::StaticClass()));
	auto* Player = Host->GetLocalPlayerController();
	ASSERT_TRUE(Player && Player->GetPawn());
	auto* Pawn = Player->GetPawn();
	auto* Camera = Cast<DCameraComponent>(Pawn->AddInstanceComponent(DCameraComponent::StaticClass(), "OffsetCamera"));
	ASSERT_TRUE(Camera);
	Camera->SetWorldLocation({120., 20., 35.});
	ASSERT_NE(Camera->GetWorldLocation(), Pawn->GetActorTransform().Translation);
	EXPECT_EQ(Player->GetPlayerViewPoint().Camera, Camera);
	EXPECT_EQ(Player->GetPlayerViewPoint().Location, Camera->GetWorldLocation());
	FWorldPartitionStreamingSource Source;
	ASSERT_TRUE(Player->GetStreamingSource(Source));
	EXPECT_EQ(Source.Location, Pawn->GetActorTransform().Translation);
	Player->bUseCameraAsStreamingSource = true;
	ASSERT_TRUE(Player->GetStreamingSource(Source));
	EXPECT_EQ(Source.Location, FVector3(120., 20., 35.));
	Camera->bActive = false;
	EXPECT_EQ(Player->GetPlayerViewPoint().Camera, nullptr);
	EXPECT_EQ(Player->GetPlayerViewPoint().Location, Pawn->GetActorTransform().Translation);
	auto* Alternate = Cast<DCameraComponent>(Pawn->AddInstanceComponent(DCameraComponent::StaticClass(), "Alternate"));
	ASSERT_TRUE(Alternate);
	EXPECT_EQ(Player->GetPlayerViewPoint().Camera, Alternate);
	Camera->bActive = true;
	EXPECT_EQ(Player->GetPlayerViewPoint().Camera, Camera);
	EXPECT_FALSE(Source.Radius.has_value());

	auto* Probe = Cast<DWorldPartitionStreamingSourceComponent>(
		Pawn->AddInstanceComponent(DWorldPartitionStreamingSourceComponent::StaticClass(), "Probe"));
	ASSERT_TRUE(Probe && Probe->GetStreamingSource(Source));
	EXPECT_FALSE(Source.Radius.has_value());
	EXPECT_EQ(Source.Location, Pawn->GetActorTransform().Translation);
	Probe->bUseGridLoadingRange = false;
	Probe->Radius = 0.;
	Probe->bForce2D = true;
	ASSERT_TRUE(Probe->GetStreamingSource(Source));
	EXPECT_EQ(Source.Radius, 0.);
	EXPECT_TRUE(Source.bForce2D);
	Host->EndPlay();
	Host->CleanupWorld();
}

TEST(FWorldStreamingTests, PartitionSourceDemandAndAdmission)
{
	using namespace Durin;
	using ETarget = EStreamingSourceTargetState;
	FModuleManager::Get().LoadModuleChecked("Engine");
	const std::array Definitions{FMountPoint{.VirtualRoot = "/Demand/", .Owner = EMountOwner::Test,
		.Root = Testing::CreateTestFixtureDirectory("Demand")}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid());
	struct FProvider : IWorldPartitionStreamingSourceProvider
	{
		std::vector<FWorldPartitionStreamingSource> Sources;
		bool GetStreamingSources(std::vector<FWorldPartitionStreamingSource>& Out) const override
		{
			Out.insert(Out.end(), Sources.begin(), Sources.end());
			return true;
		}
	} Provider;
	TStrongObjectPtr<DWorld> Host(CreateWorld(nullptr, EWorldType::PIE));
	auto* Partition = Host->CreateWorldPartition();
	auto* Grid = Cast<DRuntimePartitionGrid>(Partition->GetRuntimePartition());
	ASSERT_NE(Grid, nullptr);
	auto* Subsystem = Host->GetSubsystem<DWorldPartitionSubsystem>();
	ASSERT_TRUE(Subsystem && Subsystem->RegisterStreamingSourceProvider(&Provider));
	auto Add = [&](double Min, double Max) {
		const auto Name = std::format("Cell{}", Host->GetStreamingLevels().size());
		auto* Cell = NewObject<DWorldPartitionCell>(Host.Get(), FName(Name));
		FSoftObjectPath Path;
		EXPECT_TRUE(FSoftObjectPath::TryCreate(std::format("/Demand/{}.{}", Name, Name), Path));
		EXPECT_TRUE(Cell->SetWorldAsset(TSoftObjectPtr<DWorld>(Path)));
		Cell->BoundsMin = {Min, -1., -2.};
		Cell->BoundsMax = {Max, 1., 2.};
		Cell->PlayCellSource = NewObject<DWorld>(Cell, "Source");
		Cell->PlayCellSource->InitializePersistentLevel();
		EXPECT_TRUE(Host->AddStreamingLevel(Cell));
		return Cell;
	};
	auto* Far = Add(-80., -40.);
	auto* Near = Add(1., 95.);
	std::vector<DLevelStreaming*> LoadedOrder;
	Far->OnLevelLoaded.AddLambda([&] { LoadedOrder.push_back(Far); });
	Near->OnLevelLoaded.AddLambda([&] { LoadedOrder.push_back(Near); });
	Provider.Sources = {{"Preload", {-40., 0., 0.}, 41., ETarget::Loaded}, {"Show", {0., 0., 0.}, 40.}};
	Host->UpdateLevelStreaming();
	Host->UpdateLevelStreaming();
	ASSERT_TRUE(Far->IsLevelLoaded() && Near->IsLevelLoaded());
	EXPECT_EQ(LoadedOrder, (std::vector<DLevelStreaming*>{Near, Far}));
	auto Step = [&] { Host->Tick({}); Host->UpdateLevelStreaming(); };
	Partition->MaxCellActivationsPerFrame = 0;
	Step();
	EXPECT_FALSE(Near->IsLevelVisible());
	Partition->MaxCellActivationsPerFrame = 1;
	// A nested frame must not reset the partition budget while Near is being shown.
	const auto NestedTick = Near->OnLevelShown.AddLambda([&] {
		Host->Tick({});
		EXPECT_FALSE(Host->PrepareStartupLevels());
		EXPECT_FALSE(Host->TryStartPlay());
	});
	Step();
	Near->OnLevelShown.Remove(NestedTick);
	EXPECT_TRUE(Near->IsLevelVisible());
	EXPECT_FALSE(Far->IsLevelVisible());
	// Rebuilding the index must not replenish the current tick's activation budget.
	auto* Replacement = Add(3000., 3010.);
	Host->UpdateLevelStreaming();
	EXPECT_FALSE(Far->IsLevelVisible());
	Step();
	EXPECT_TRUE(Far->IsLevelVisible());
	ASSERT_EQ(Host->GetLevels().size(), 3u);
	EXPECT_EQ(Host->GetLevels()[1].Get(), Near->GetLoadedLevel());
	EXPECT_EQ(Host->GetLevels()[2].Get(), Far->GetLoadedLevel());
	Provider.Sources.pop_back();
	Step();
	EXPECT_FALSE(Far->IsLevelVisible());
	EXPECT_TRUE(Far->IsLevelLoaded());
	Provider.Sources = {{"Moved", {95., 0., 0.}, 0.}};
	Step();
	EXPECT_FALSE(Far->IsLevelLoaded());
	EXPECT_TRUE(Near->IsLevelVisible());
	Provider.Sources.clear();
	Step();
	EXPECT_FALSE(Near->IsLevelLoaded());
	// Both bounds are 20.5 units away. The earlier placement wins the tie.
	Provider.Sources = {{"Tie", {-19.5, 0., 0.}, 20.5}};
	for (int Frame = 0; Frame < 3; ++Frame) Step();
	EXPECT_TRUE(Far->IsLevelVisible());
	EXPECT_FALSE(Near->IsLevelVisible());
	Provider.Sources.clear();
	Step();
	// Activation outranks a nearer preload, but cannot displace an in-flight load.
	using EState = DLevelStreaming::ECurrentState;
	ASSERT_EQ(Partition->MaxLoadingStreamingCells, 4u);
	Partition->MaxLoadingStreamingCells = 1;
	Provider.Sources = {{"Preload", {1., 0., 0.}, 0., ETarget::Loaded}, {"Show", {-39., 0., 0.}, 1.}};
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Far->GetCurrentState(), EState::Loading);
	EXPECT_EQ(Near->GetCurrentState(), EState::Unloaded);
	Provider.Sources[0].TargetState = ETarget::Activated;
	Provider.Sources[1].TargetState = ETarget::Loaded;
	Host->UpdateLevelStreaming();
	EXPECT_TRUE(Far->IsLevelLoaded());
	EXPECT_EQ(Near->GetCurrentState(), EState::Unloaded);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Near->GetCurrentState(), EState::Loading);
	Provider.Sources.clear();
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Near->GetCurrentState(), EState::Unloaded);
	EXPECT_EQ(Far->GetCurrentState(), EState::Unloaded);

	// Zero removes the loading cap independently of the activation budget.
	Partition->MaxLoadingStreamingCells = 0;
	Provider.Sources = {{"Both", {0., 0., 0.}, 40.}};
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Near->GetCurrentState(), EState::Loading);
	EXPECT_EQ(Far->GetCurrentState(), EState::Loading);
	Partition->MaxLoadingStreamingCells = 1;
	Provider.Sources = {{"Replacement", {3000., 0., 0.}, 0.}};
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Near->GetCurrentState(), EState::Unloaded);
	EXPECT_EQ(Far->GetCurrentState(), EState::Unloaded);
	EXPECT_EQ(Replacement->GetCurrentState(), EState::Loading);
	Provider.Sources.clear();
	Host->UpdateLevelStreaming();
	Partition->MaxLoadingStreamingCells = 4;
	// Compare the indexed policy to an independent scan as sources cross seams.
	for (int X = -32; X <= 32; ++X) Add(X * 40., X * 40. + 2.);
	Add(-100000., 100000.);
#if DURIN_WITH_EDITOR && DO_CHECK
	Provider.Sources = {{"Sparse", {800., 0., 0.}, 0., ETarget::Loaded}};
	Host->UpdateLevelStreaming();
	EXPECT_EQ(FWorldLevelTestAccess::BoundsChecks(*Partition), 2u);
	EXPECT_EQ(FWorldLevelTestAccess::CellAdvances(*Partition), 2u);
	Host->UpdateLevelStreaming();
	Host->UpdateLevelStreaming();
	EXPECT_EQ(FWorldLevelTestAccess::CellAdvances(*Partition), 0u);
	Provider.Sources.clear();
	Host->UpdateLevelStreaming();
	EXPECT_EQ(FWorldLevelTestAccess::CellAdvances(*Partition), 2u);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(FWorldLevelTestAccess::BoundsChecks(*Partition), 0u);
	EXPECT_EQ(FWorldLevelTestAccess::CellAdvances(*Partition), 0u);
#endif
	auto Compare = [&] {
		Host->UpdateLevelStreaming();
		for (const auto& Entry : Host->GetStreamingLevels())
		{
			auto* Cell = Cast<DWorldPartitionCell>(Entry.Get());
			if (!Cell) continue;
			bool Loaded = false, Visible = false;
			for (const auto& Source : Provider.Sources)
			{
				const double Radius = Source.Radius.value_or(Grid->LoadingRange);
				if (!std::isfinite(Source.Location.x) || !std::isfinite(Source.Location.y) || !std::isfinite(Source.Location.z)
					|| !std::isfinite(Radius) || Radius < 0.) continue;
				const double X = Source.Location.x, Y = Source.Location.y;
				const double DX = std::max({0., Cell->BoundsMin.x - X, X - Cell->BoundsMax.x});
				const double DY = std::max({0., Cell->BoundsMin.y - Y, Y - Cell->BoundsMax.y});
				const double Z = Source.Location.z;
				const double DZ = Grid->bIs2D || Source.bForce2D ? 0. :
					std::max({0., Cell->BoundsMin.z - Z, Z - Cell->BoundsMax.z});
				if (DX * DX + DY * DY + DZ * DZ <= Radius * Radius)
				{
					Loaded = true;
					Visible |= Source.TargetState == ETarget::Activated;
				}
			}
			EXPECT_EQ(Cell->ShouldBeLoaded(), Loaded) << Cell->BoundsMin.x;
			EXPECT_EQ(Cell->ShouldBeVisible(), Visible) << Cell->BoundsMin.x;
		}
	};
	Provider.Sources = {{"Default", {0., 0., 500.}}};
	Grid->LoadingRange = 40.;
	Compare();
	EXPECT_TRUE(Far->ShouldBeLoaded());
	Grid->LoadingRange = 39.;
	Compare();
	EXPECT_FALSE(Far->ShouldBeLoaded());
	EXPECT_TRUE(Near->ShouldBeLoaded());
	Provider.Sources.front().Radius = 0.;
	Compare();
	EXPECT_FALSE(Near->ShouldBeLoaded());
	for (int X = -240; X <= 240; X += 12)
	{
		Provider.Sources = {{"Move", {double(X), 4., 0.}, 5.}, {"Wide", {-double(X), 0., 0.}, 81., ETarget::Loaded}};
		Compare();
	}
	Grid->bIs2D = false;
	Grid->GridOrigin = {-3., 6., 11.};
	Provider.Sources = {{"Touch", {0., 0., 32.}, 50.}};
	Compare();
	EXPECT_TRUE(Far->ShouldBeVisible());
	Provider.Sources.front().Location.z += 1.;
	Compare();
	EXPECT_FALSE(Far->ShouldBeLoaded());
	Provider.Sources.push_back({"Projected", {0., 0., 500.}, 40., ETarget::Loaded, true});
	Compare();
	EXPECT_TRUE(Far->ShouldBeLoaded());
	EXPECT_FALSE(Far->ShouldBeVisible());
	EXPECT_TRUE(Near->ShouldBeVisible());
	// A new entry must be visible to both query modes after a projected query.
	auto* Added = Add(2000., 2010.);
	Provider.Sources = {{"Above", {2000., 0., 500.}, 0., ETarget::Loaded, true}};
	Compare();
	EXPECT_TRUE(Added->ShouldBeLoaded());
	Provider.Sources.front().bForce2D = false;
	Compare();
	EXPECT_FALSE(Added->ShouldBeLoaded());
	Provider.Sources.front().Location.z = 2.;
	Compare();
	EXPECT_TRUE(Added->ShouldBeLoaded());
	Grid->CellSize = 7.;
	Provider.Sources = {{"Large", {0., 0., 0.}, 1.e20}};
	Compare();
	Provider.Sources = {{"Invalid", {std::numeric_limits<double>::quiet_NaN(), 0., 0.}, 1.},
		{"BadHeight", {0., 0., std::numeric_limits<double>::infinity()}, 100.},
		{"Negative", {}, -1.}, {"Infinite", {}, std::numeric_limits<double>::infinity()}};
	Compare();
	// A direct placement appended after indexing retains its own independent request.
	Provider.Sources.clear();
	auto* Direct = NewObject<DLevelStreaming>(Host.Get(), "Direct");
	ASSERT_TRUE(Direct->SetWorldAsset(Far->GetWorldAsset()));
	ASSERT_TRUE(Host->AddStreamingLevel(Direct));
	Direct->SetShouldBeLoaded(true);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Direct->GetCurrentState(), DLevelStreaming::ECurrentState::Loading);
	EXPECT_FALSE(Far->ShouldBeLoaded());
	Direct->SetShouldBeLoaded(false);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Direct->GetCurrentState(), DLevelStreaming::ECurrentState::Unloaded);
	EXPECT_TRUE(Subsystem->UnregisterStreamingSourceProvider(&Provider));
	Host->CleanupWorld();
}

TEST(FWorldStreamingTests, SingleCellActivationWork)
{
	using namespace Durin;
	using EState = DLevelStreaming::ECurrentState;
	const std::array Definitions{FMountPoint{.VirtualRoot = "/CellWork/", .Owner = EMountOwner::Test,
		.Root = Testing::CreateTestFixtureDirectory("CellWork")}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid());
	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	TStrongObjectPtr<DWorld> Host(CreateWorld(nullptr, EWorldType::PIE, &Factory));
	auto* Partition = Host->CreateWorldPartition();
	// A one-nanosecond slice forces a yield at the first time check, without sleeping.
	Host->LevelStreamingActorsUpdateTimeLimit = 0.000001;
	Host->LevelStreamingUnregisterComponentsTimeLimit = 0.000001;
	ASSERT_NE(Host->SpawnActor<APlayerStart>(), nullptr);
	ASSERT_TRUE(Host->TryStartPlay(AGameMode::StaticClass()));
	auto* Cell = NewObject<DWorldPartitionCell>(Host.Get(), "WorkCell");
	FSoftObjectPath Path;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/CellWork/WorkCell.WorkCell", Path));
	ASSERT_TRUE(Cell->SetWorldAsset(TSoftObjectPtr<DWorld>(Path)));
	ASSERT_TRUE(Host->AddStreamingLevel(Cell));
	Cell->PlayCellSource = NewObject<DWorld>(Cell, "CellWorld");
	auto* Source = Cell->PlayCellSource->InitializePersistentLevel();
	constexpr int Count = 64;
	for (int Index = 0; Index < Count; ++Index)
	{
		auto* Actor = Source->SpawnActor<APointLightActor>(FName(std::format("Light{}", Index)));
		ASSERT_NE(Actor, nullptr);
		auto* Box = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Box"));
		ASSERT_NE(Box, nullptr);
		Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	}
	Host->UpdateLevelStreaming();
	auto* Policy = GDObjectArray.FindObjectWithOuter(Partition, "StreamingPolicy");
	ASSERT_TRUE(Policy);
	EXPECT_TRUE(Policy->HasAnyObjectFlags(EObjectFlags::Transient));
	ASSERT_EQ(Cell->GetCurrentState(), EState::Loading);
	const auto Start = std::chrono::steady_clock::now();
	Host->UpdateLevelStreaming();
	[[maybe_unused]] const auto InstanceTime = std::chrono::steady_clock::now() - Start;
	ASSERT_EQ(Cell->GetCurrentState(), EState::LoadedNotVisible) << Cell->GetLastError();
	auto* Level = Cell->GetLoadedLevel();
	ASSERT_EQ(Level->GetActors().size(), Count);
	const auto BaselineBodies = Host->GetPhysicsScene().GetBodyCount();
	auto* Controller = Host->GetLocalPlayerController();
	int Shown = 0, Hidden = 0;
	Cell->OnLevelShown.AddLambda([&] { ++Shown; });
	Cell->OnLevelHidden.AddLambda([&] { ++Hidden; });
	auto Step = [&] { Host->Tick({.DeltaSeconds = 0.01f}); Host->UpdateLevelStreaming(); };
	auto Begun = [&] {
		return std::ranges::count_if(Level->GetActors(), [](const auto& Actor) { return Actor->HasBegunPlay(); });
	};
	// Withdraw after visibility, during registration, then during BeginPlay.
	for (int Pass = 0; Pass < 3; ++Pass)
	{
		const bool bReuse = Pass != 2;
		const int Previous = Shown;
#if DURIN_WITH_EDITOR && DO_CHECK
		FWorldLevelTestAccess::TakeMembershipProbes(*Level);
#endif
		Step();
		ASSERT_EQ(Cell->GetCurrentState(), EState::MakingVisible);
		EXPECT_FALSE(Level->IsVisible());
		EXPECT_TRUE(Host->ContainsActor(Level->GetActors().back().Get()));
		EXPECT_EQ(Scene.Lights.size(), 1u);
		EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), BaselineBodies + 1);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Partition, "StreamingPolicy"), Policy);
		if (Pass == 1) Controller->bEnableStreamingSource = false;
		for (int Frame = 0; Frame < Count * 2 && !Begun(); ++Frame) Step();
		EXPECT_EQ(Scene.Lights.size(), Count);
		EXPECT_GT(Begun(), 0);
		EXPECT_LT(Begun(), Count);
		EXPECT_EQ(Shown, Previous);
		if (Pass == 2) Controller->bEnableStreamingSource = false;
		for (int Frame = 0; Frame < Count && Previous == Shown; ++Frame) Step();
		ASSERT_EQ(Shown, Previous + 1);
#if DURIN_WITH_EDITOR && DO_CHECK
		const auto Probes = FWorldLevelTestAccess::TakeMembershipProbes(*Level);
		DURIN_INFO("Cell activation: {} actors, {} actor membership probes, instance update {} us",
			Count, Probes, std::chrono::duration_cast<std::chrono::microseconds>(InstanceTime).count());
		EXPECT_LE(Probes, Count * 5);
#endif
		if (Pass == 0)
		{
			ASSERT_TRUE(Level->IsVisible());
			EXPECT_EQ(Begun(), Count);
			Controller->bEnableStreamingSource = false;
			Step();
		}
		ASSERT_EQ(Cell->GetCurrentState(), EState::MakingInvisible);
		EXPECT_FALSE(Level->IsVisible());
		EXPECT_FALSE(Host->ContainsActor(Level->GetActors().front().Get()));
		EXPECT_EQ(Hidden, Previous);
		// UE finishes incremental unregistration before routing streaming EndPlay.
		EXPECT_EQ(Begun(), Count);
		EXPECT_LT(Scene.Lights.size(), Count);
		EXPECT_GT(Scene.Lights.size(), 0u);
		EXPECT_FALSE(Level->GetActors().front()->GetRootComponent()->IsRegistered());
		Controller->bEnableStreamingSource = bReuse;
		if (!bReuse) ASSERT_TRUE(Host->DestroyActor(Level->GetActors().front().Get()));
		for (int Frame = 0; Frame < Count && Cell->GetCurrentState() == EState::MakingInvisible; ++Frame) Step();
		ASSERT_EQ(Cell->GetCurrentState(), bReuse ? EState::LoadedNotVisible : EState::Unloaded);
		EXPECT_EQ(Hidden, Shown);
		EXPECT_EQ(Cell->GetLoadedLevel(), bReuse ? Level : nullptr);
		if (bReuse) EXPECT_EQ(Begun(), 0);
		EXPECT_TRUE(Scene.Lights.empty());
		EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), BaselineBodies);
	}
	// One large actor can span updates. The next actor must wait until it finishes.
	for (int Index = 0; Index < 12; ++Index)
	{
		auto* Box = Cast<DBoxComponent>(Source->GetActors().front()->AddInstanceComponent(
			DBoxComponent::StaticClass(), FName(std::format("Extra{}", Index))));
		ASSERT_TRUE(Box);
		Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	}
	Controller->bEnableStreamingSource = true;
	Step();
	Step();
	ASSERT_EQ(Cell->GetCurrentState(), EState::LoadedNotVisible);
	Level = Cell->GetLoadedLevel();
	Step();
	ASSERT_EQ(Scene.Lights.size(), 1u);
	EXPECT_GT(Host->GetPhysicsScene().GetBodyCount(), BaselineBodies);
	EXPECT_LT(Host->GetPhysicsScene().GetBodyCount(), BaselineBodies + 13);
	CollectGarbage(EObjectFlags::Standalone);
	Step();
	EXPECT_EQ(Scene.Lights.size(), 1u);
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), BaselineBodies + 13);
	auto* Next = Cast<APointLightActor>(Level->GetActors()[2].Get());
	ASSERT_TRUE(Next);
	Scene.AfterAddLight = [&] {
		ASSERT_TRUE(Host->DestroyActor(Level->GetActors().front().Get()));
		ASSERT_TRUE(Host->DestroyActor(Level->GetActors().back().Get()));
		ASSERT_TRUE(Level->SpawnActor<ACameraActor>());
	};
	Step();
	Scene.AfterAddLight = {};
	CollectGarbage(EObjectFlags::Standalone);
	Step();
	EXPECT_TRUE(Next->GetLightComponent()->IsRegistered());
	EXPECT_EQ(Scene.Lights.size(), 2u);
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), BaselineBodies + 2);
	for (int Frame = 0; Frame < Count && Begun() == 1; ++Frame) Step();
	ASSERT_EQ(Cell->GetCurrentState(), EState::MakingVisible);
	ASSERT_GT(Begun(), 1);
	ASSERT_TRUE(Host->DestroyActor(Level->GetActors().front().Get()));
	auto* NextBegin = Level->GetActors()[Begun() - 1].Get(); // The spawned camera already began play.
	ASSERT_FALSE(NextBegin->HasBegunPlay());
	Step();
	EXPECT_TRUE(NextBegin->HasBegunPlay());
	// Standalone EndPlay ends gameplay without changing streaming residency.
	Host->EndPlay();
	EXPECT_EQ(Begun(), 0);
	EXPECT_EQ(Cell->GetCurrentState(), EState::MakingVisible);
	EXPECT_EQ(Scene.Lights.size(), Count - 3);
	Host->CleanupWorld();
	EXPECT_EQ(Shown, 3);
	EXPECT_EQ(Hidden, Shown);
	EXPECT_EQ(Cell->GetCurrentState(), EState::Unloaded);
	EXPECT_TRUE(Scene.Lights.empty());
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), 0u);
}

TEST(FWorldStreamingTests, RepeatedMapPlacementsHaveIndependentResidencyAndGameplay)
{
	using namespace Durin;
	using EState = DLevelStreaming::ECurrentState;
	const auto Root = Testing::GetTestWorkDirectory() / "StreamedInstances";
	std::filesystem::create_directories(Root);
	const std::array Definitions{FMountPoint{.VirtualRoot = "/StreamedInstances/", .Owner = EMountOwner::Test, .Root = Root, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Mounts(Definitions);
	ASSERT_TRUE(Mounts.IsValid());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/StreamedInstances/Room", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	auto* Marker = Map->GetPersistentLevel()->SpawnActor<APointLightActor>("Marker");
	ASSERT_NE(Marker, nullptr);
	ASSERT_TRUE(Marker->SetActorLocation({2, 0, 0}));
	auto* Box = Cast<DBoxComponent>(Marker->AddInstanceComponent(DBoxComponent::StaticClass(), "Collision"));
	ASSERT_NE(Box, nullptr);
	Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	ASSERT_TRUE(Map->GetPersistentLevel()->SpawnActor<APostProcessVolume>("Volume"));
	ASSERT_TRUE(SavePackage(Map->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));

	FWorldSceneLifecycleTestScene Scene;
	Durin::FWorldSceneTestRenderer Factory(Scene);
	TStrongObjectPtr<DWorld> Host(CreateWorld(nullptr, Durin::EWorldType::Game, &Factory));
	auto AddEntry = [&](FName Name, double X) {
		auto* Entry = NewObject<DLevelStreaming>(Host.Get(), Name);
		EXPECT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path))));
		EXPECT_TRUE(Entry->SetInitialTarget(ELevelPlacementTarget::LoadedHidden));
		FTransform EntryTransform;
		EntryTransform.Translation.x = X;
		EXPECT_TRUE(Entry->SetLevelTransform(EntryTransform));
		EXPECT_TRUE(Host->AddStreamingLevel(Entry));
		return Entry;
	};
	FPackagePath Missing;
	ASSERT_TRUE(FPackagePath::TryCreate("/StreamedInstances/Missing", Missing));
	const TSoftObjectPtr<DWorld> MissingAsset(Testing::MakePackageLeafAssetObjectPathForTests(Missing));
	auto* East = AddEntry("East", 10);
	auto* West = AddEntry("West", 100);
	auto Await = [&](DLevelStreaming& Entry, EState State) {
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (Entry.GetCurrentState() != State && std::chrono::steady_clock::now() < Deadline)
		{
			ProcessAsyncLoading(10, 100);
			Host->UpdateLevelStreaming();
			if (Entry.GetCurrentState() == EState::FailedToLoad) break;
			std::this_thread::yield();
		}
		return Entry.GetCurrentState() == State;
	};
	int Shown = 0, Hidden = 0;
	auto CheckBoundary = [&](bool Visible) {
		auto* Level = East->GetLoadedLevel();
		ASSERT_NE(Level, nullptr);
		auto* Actor = Level->FindActorByName("Marker");
		ASSERT_NE(Actor, nullptr);
		EXPECT_EQ(Host->GetCurrentLevel(), Host->GetPersistentLevel());
		EXPECT_EQ(Level->GetWorld(), Visible ? Host.Get() : nullptr);
		EXPECT_EQ(Host->ContainsActor(Actor), Visible);
		EXPECT_EQ(Actor->GetRootComponent()->IsRegistered(), Visible);
		EXPECT_EQ(Actor->HasBegunPlay(), Visible && Host->HasBegunPlay());
	};
	East->OnLevelShown.AddLambda([&] { ++Shown; CheckBoundary(true); });
	const auto HiddenHandle = East->OnLevelHidden.AddLambda([&] { ++Hidden; CheckBoundary(false); });
	std::vector<EState> Boundaries;
	East->OnLevelLoaded.AddLambda([&] { Boundaries.push_back(East->GetCurrentState()); });
	East->OnLevelShown.AddLambda([&] { Boundaries.push_back(East->GetCurrentState()); });
	East->OnLevelHidden.AddLambda([&] { Boundaries.push_back(East->GetCurrentState()); });
	East->OnLevelUnloaded.AddLambda([&] { Boundaries.push_back(East->GetCurrentState()); });
	West->SetShouldBeVisible(true);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(East->GetCurrentState(), EState::Loading);
	EXPECT_FALSE(East->SetWorldAsset(MissingAsset));
	East->SetShouldBeVisible(true);
	East->SetShouldBeLoaded(false);
	EXPECT_EQ(East->DetermineTargetState(), ELevelPlacementTarget::Unloaded);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(East->GetCurrentState(), EState::Unloaded);
	EXPECT_TRUE(East->ShouldBeVisible());
	ASSERT_TRUE(East->SetWorldAsset(MissingAsset));
	East->SetShouldBeLoaded(true);
	ASSERT_TRUE(Await(*East, EState::FailedToLoad));
	EXPECT_FALSE(East->IsLevelLoaded());
	ASSERT_TRUE(East->SetWorldAsset(West->GetWorldAsset()));
	EXPECT_EQ(East->GetCurrentState(), EState::Unloaded);
	EXPECT_TRUE(East->GetLastError().empty());
	East->SetShouldBeLoaded(false);
	ASSERT_TRUE(Await(*West, EState::LoadedVisible)) << West->GetLastError();
	EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Host), 1u);
	EXPECT_TRUE(Boundaries.empty());

	// Before BeginPlay, hiding a level does not end play or break a valid pair.
	auto* ResidentController = Host->SpawnActor<APlayerController>();
	auto* ResidentPawn = Host->SpawnActor<APawn>();
	auto* WestPawn = West->GetLoadedLevel()->SpawnActor<APawn>();
	auto* WestController = West->GetLoadedLevel()->SpawnActor<AController>();
	ASSERT_TRUE(ResidentController && ResidentPawn && WestPawn && WestController);
	ResidentController->Possess(WestPawn);
	WestController->Possess(ResidentPawn);
	West->SetShouldBeVisible(false);
	ASSERT_TRUE(Await(*West, EState::LoadedNotVisible));
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Host), 0u);
	EXPECT_EQ(ResidentController->GetPawn(), WestPawn);
	EXPECT_EQ(WestPawn->GetController(), ResidentController);
	EXPECT_EQ(WestController->GetPawn(), ResidentPawn);
	EXPECT_EQ(ResidentPawn->GetController(), WestController);

	// Unload retires the instance even when both directions have incoming hard references.
	TWeakObjectPtr<DLevel> OldWest(West->GetLoadedLevel());
	West->SetShouldBeLoaded(false);
	ASSERT_TRUE(Await(*West, EState::Unloaded));
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Host), 0u);
	EXPECT_FALSE(OldWest.IsValid());
	EXPECT_FALSE(ResidentController->GetPawn());
	EXPECT_FALSE(ResidentPawn->GetController());
	West->SetShouldBeLoaded(true);
	West->SetShouldBeVisible(true);
	ASSERT_TRUE(Await(*West, EState::LoadedVisible));
	EXPECT_FALSE(West->SetWorldAsset(MissingAsset));
	EXPECT_FALSE(West->SetLevelTransform(FTransform{}));
	East->SetShouldBeLoaded(true);
	East->SetShouldBeVisible(false);
	ASSERT_TRUE(Await(*East, EState::LoadedNotVisible)) << East->GetLastError();
	EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Host), 1u);
	EXPECT_EQ(Host->GetLevels().size(), 2u);
	EXPECT_EQ(East->GetLoadedLevel()->GetWorld(), nullptr);
	East->SetShouldBeVisible(true);
	ASSERT_TRUE(Await(*East, EState::LoadedVisible));
	EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Host), 2u);
	ASSERT_EQ(Host->GetLevels().size(), 3u);
	EXPECT_EQ(Host->GetLevels()[1].Get(), West->GetLoadedLevel());
	EXPECT_EQ(Host->GetLevels()[2].Get(), East->GetLoadedLevel());
	auto* A = Cast<APointLightActor>(East->GetLoadedLevel()->FindActorByName("Marker"));
	auto* B = Cast<APointLightActor>(West->GetLoadedLevel()->FindActorByName("Marker"));
	ASSERT_TRUE(A && B && A != B);
	ASSERT_NE(A->GetLevel()->GetOuter(), B->GetLevel()->GetOuter());
	EXPECT_EQ(A->GetActorTransform().Translation.x, 12);
	EXPECT_EQ(B->GetActorTransform().Translation.x, 102);
	auto* Placed = Host->SpawnActor<ACameraActor>(FActorSpawnParameters{.OverrideLevel = B->GetLevel()});
	ASSERT_NE(Placed, nullptr);
	EXPECT_EQ(Placed->GetActorTransform().Translation.x, 100);
	ASSERT_TRUE(Placed->SetActorLocation({120, 0, 0}));
	EXPECT_EQ(Placed->GetRootComponent()->GetRelativeTransform().Translation.x, 20);
	auto* Source = East->GetWorldAsset().Get();
	ASSERT_NE(Source, nullptr);
	EXPECT_EQ(Source->GetPersistentLevel()->FindActorByName("Marker")->GetActorTransform().Translation.x, 2);
	EXPECT_EQ(Scene.Lights.size(), 2u);
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), 2u);
	auto* Observer = Host->SpawnActor<FEndPlayTestActor>(FActorSpawnParameters{.Owner = A});
	auto* VisitingPawn = A->GetLevel()->SpawnActor<APawn>();
	auto* AwayController = A->GetLevel()->SpawnActor<AController>();
	ASSERT_TRUE(Observer && VisitingPawn && AwayController);
	ResidentController->Possess(ResidentPawn);
	ASSERT_TRUE(Host->SpawnActor<APlayerStart>());
	ASSERT_TRUE(Host->TryStartPlay(AGameMode::StaticClass()));
	EXPECT_TRUE(A->HasBegunPlay() && B->HasBegunPlay());
	auto* Player = Host->GetLocalPlayerController();
	ASSERT_TRUE(Player);
	auto* InitialPawn = Player->GetPawn();
	ASSERT_TRUE(InitialPawn);
	Player->Possess(VisitingPawn);
	AwayController->Possess(InitialPawn);
	ASSERT_EQ(Player->GetPawn(), VisitingPawn);
	ASSERT_EQ(InitialPawn->GetController(), AwayController);
	Player->SetViewTarget(Placed);
	FWorldPartitionStreamingSource ViewSource;
	ASSERT_TRUE(Player->GetStreamingSource(ViewSource));
	EXPECT_EQ(ViewSource.Location.x, 120);
	ResidentController->SetViewTarget(A);
	ASSERT_EQ(ResidentController->GetViewTarget(), A);
	auto* Incoming = Host->SpawnActor<AActor>(FActorSpawnParameters{.OverrideLevel = B->GetLevel(), .Owner = A});
	auto* Outgoing = Host->SpawnActor<AActor>(FActorSpawnParameters{.OverrideLevel = A->GetLevel(), .Owner = B});
	ASSERT_NE(Incoming, nullptr);
	ASSERT_NE(Outgoing, nullptr);
	ASSERT_EQ(Incoming->GetOwner(), A);
	ASSERT_EQ(Outgoing->GetOwner(), B);
	const auto EndHistory = Observer->History;
	// A later EndPlay can re-register a component on an actor whose EndPlay already ran.
	Observer->AfterEndPlay = [&] {
		// The pawn's own EndPlay has not run yet.
		EXPECT_EQ(Player->GetPawn(), VisitingPawn);
		EXPECT_EQ(VisitingPawn->GetController(), Player);
		EXPECT_FALSE(A->HasBegunPlay());
		EXPECT_FALSE(A->GetLightComponent()->IsRegistered());
		A->GetLightComponent()->RegisterComponent();
		EXPECT_TRUE(A->GetLightComponent()->IsRegistered());
	};
	auto& Timers = Host->GetTimerManager();
	int ComponentCalls = 0;
	const auto ComponentTimer = Timers.SetTimerForObjectNextTick(A->GetLightComponent(), [&](DObject&) { ++ComponentCalls; });
	ASSERT_TRUE(Timers.PauseTimer(ComponentTimer));
	int LevelCalls = 0;
	Timers.SetTimerForObjectNextTick(A->GetLevel(), [&](DObject&) { ++LevelCalls; });
	const auto LevelTimer = Timers.SetTimerForObjectNextTick(A->GetLevel(), [&](DObject&) { ++LevelCalls; });
	ASSERT_TRUE(Timers.PauseTimer(LevelTimer));
	int EastCalls = 0, WestCalls = 0;
	const auto EastTimer = Timers.SetTimerForObject(A, 0.5, [&](DObject&) { ++EastCalls; });
	auto WestTimer = Timers.SetTimerForObject(B, 1, [&](DObject&) { ++WestCalls; });
	East->SetShouldBeVisible(false);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(East->GetCurrentState(), EState::LoadedNotVisible);
	EXPECT_EQ(East->GetLoadedLevel(), A->GetLevel());
	East->SetShouldBeVisible(false);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Hidden, 1);
	EXPECT_FALSE(A->HasBegunPlay());
	EXPECT_EQ(Player->GetPawn(), nullptr);
	EXPECT_EQ(Player->GetViewTarget(), Placed);
	EXPECT_EQ(ResidentController->GetViewTarget(), ResidentPawn);
	EXPECT_EQ(VisitingPawn->GetController(), nullptr);
	EXPECT_TRUE(Host->ContainsActor(InitialPawn));
	EXPECT_EQ(InitialPawn->GetController(), nullptr);
	EXPECT_EQ(AwayController->GetPawn(), nullptr);
	EXPECT_TRUE(EndHistory->HadOwner);
	EXPECT_EQ(Observer->GetOwner(), A);
	EXPECT_EQ(Incoming->GetOwner(), A);
	EXPECT_EQ(Outgoing->GetOwner(), B);
	EXPECT_TRUE(B->HasBegunPlay());
	EXPECT_EQ(EndHistory->Actor, std::vector{EEndPlayReason::RemovedFromWorld});
	EXPECT_EQ(EndHistory->Component, EndHistory->Actor);
	Observer->AfterEndPlay = {};
	EXPECT_FALSE(A->GetLightComponent()->IsRegistered());
	EXPECT_TRUE(Timers.IsTimerPaused(ComponentTimer));
	EXPECT_TRUE(Timers.IsTimerActive(EastTimer));
	EXPECT_TRUE(Timers.IsTimerActive(WestTimer));
	Host->Tick({.DeltaSeconds = 0});
	EXPECT_EQ(LevelCalls, 1);
	EXPECT_TRUE(Timers.IsTimerPaused(LevelTimer));
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), 1u);
	EXPECT_EQ(Scene.Lights.size(), 1u);
	EXPECT_TRUE(Scene.Lights.contains(B->GetLightComponent()));
	const auto RestartHandle = East->OnLevelShown.AddLambda([&] {
		EXPECT_TRUE(Host->GetGameMode()->RestartPlayer(Player));
		East->SetShouldBeVisible(false);
		Host->UpdateLevelStreaming();
		EXPECT_TRUE(East->IsLevelVisible());
		East->SetShouldBeVisible(true);
		EXPECT_FALSE(East->SetWorldAsset(MissingAsset));
	});
	// A running World can contain streamed actors still awaiting BeginPlay.
	East->SetShouldBeVisible(true);
	const auto PreviousLimit = Host->LevelStreamingActorsUpdateTimeLimit;
	Host->LevelStreamingActorsUpdateTimeLimit = 0.000001;
	Host->UpdateLevelStreaming();
	ASSERT_EQ(East->GetCurrentState(), EState::MakingVisible);
	ASSERT_TRUE(Host->ContainsActor(VisitingPawn) && Host->ContainsActor(AwayController));
	ASSERT_FALSE(VisitingPawn->HasBegunPlay() || AwayController->HasBegunPlay());
	ResidentController->Possess(VisitingPawn);
	AwayController->Possess(ResidentPawn);
	EXPECT_EQ(ResidentController->GetPawn(), VisitingPawn);
	EXPECT_EQ(ResidentPawn->GetController(), AwayController);
	Host->LevelStreamingActorsUpdateTimeLimit = PreviousLimit;
	ASSERT_TRUE(Await(*East, EState::LoadedVisible));
	East->OnLevelShown.Remove(RestartHandle);
	ASSERT_TRUE(Timers.UnpauseTimer(LevelTimer));
	ASSERT_TRUE(Timers.UnpauseTimer(ComponentTimer));
	Host->Tick({.DeltaSeconds = 0.5});
	EXPECT_EQ(EastCalls, 1);
	EXPECT_EQ(ComponentCalls, 1);
	EXPECT_EQ(LevelCalls, 2);
	const auto UnloadTimer = Timers.SetTimerForObject(A->GetLevel(), 1, [](DObject&) { ADD_FAILURE(); });
	ASSERT_TRUE(Timers.IsTimerActive(UnloadTimer));
	ASSERT_TRUE(Player->GetPawn());
	EXPECT_EQ(Player->GetPawn()->GetLevel(), Host->GetPersistentLevel());
	EXPECT_TRUE(Player->GetPawn()->HasBegunPlay());
	EXPECT_TRUE(A->HasBegunPlay());
	EXPECT_EQ(A->GetActorTransform().Translation.x, 12);
	EXPECT_EQ(Shown, 2);
	EXPECT_EQ(ResidentController->GetViewTarget(), VisitingPawn);
	Player->SetViewTarget(A);
	EXPECT_EQ(Observer->GetOwner(), A);
	EXPECT_EQ(Incoming->GetOwner(), A);
	EXPECT_EQ(Outgoing->GetOwner(), B);
	ASSERT_TRUE(Host->DestroyActor(Observer));
	EXPECT_EQ(EndHistory->Actor, (std::vector{EEndPlayReason::RemovedFromWorld, EEndPlayReason::Destroyed}));
	EXPECT_EQ(EndHistory->Component, EndHistory->Actor);
	TWeakObjectPtr<AActor> OldA(A);
	const auto RetargetHandle = East->OnLevelUnloaded.AddLambda([&] {
		EXPECT_TRUE(East->SetWorldAsset(MissingAsset));
	});
	East->SetShouldBeLoaded(false);
	Host->UpdateLevelStreaming();
	East->OnLevelUnloaded.Remove(RetargetHandle);
	EXPECT_EQ(East->GetWorldAsset(), MissingAsset);
	ASSERT_TRUE(East->SetWorldAsset(West->GetWorldAsset()));
	EXPECT_FALSE(East->IsLevelLoaded());
	EXPECT_EQ(Hidden, 2);
	EXPECT_EQ(Incoming->GetOwner(), nullptr);
	EXPECT_FALSE(ResidentController->GetPawn());
	EXPECT_FALSE(ResidentPawn->GetController());
	EXPECT_EQ(Boundaries, (std::vector{EState::LoadedNotVisible, EState::LoadedVisible,
		EState::LoadedNotVisible, EState::LoadedVisible, EState::LoadedNotVisible, EState::Unloaded}));
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(OldA.IsValid());
	EXPECT_EQ(Player->GetViewTarget(), Player->GetPawn());
	EXPECT_EQ(B, West->GetLoadedLevel()->FindActorByName("Marker"));
	Host->Tick({.DeltaSeconds = 1});
	EXPECT_FALSE(Timers.IsTimerActive(UnloadTimer));
	EXPECT_EQ(WestCalls, 1);
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), 1u);

	Scene.AfterAddLight = [&] { East->SetShouldBeLoaded(false); };
	East->SetShouldBeLoaded(true);
	ASSERT_TRUE(Await(*East, EState::LoadedNotVisible));
	Boundaries.clear();
	Host->UpdateLevelStreaming();
	EXPECT_EQ(Boundaries, (std::vector{EState::LoadedVisible, EState::LoadedNotVisible, EState::Unloaded}));
	EXPECT_EQ(Shown, 3);
	EXPECT_EQ(Hidden, 3);
	Scene.AfterAddLight = {};
	East->SetShouldBeLoaded(true);
	ASSERT_TRUE(Await(*East, EState::LoadedVisible)) << East->GetLastError();
	EXPECT_EQ(Shown, 4);
	auto* Reloaded = East->GetLoadedLevel()->FindActorByName("Marker");
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Incoming->GetOwner(), nullptr);
	auto* Child = Host->SpawnActor<AActor>(FActorSpawnParameters{.Owner = Reloaded});
	ASSERT_NE(Child, nullptr);
	EXPECT_TRUE(B->HasBegunPlay());
	EXPECT_EQ(Scene.Lights.size(), 2u);
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), 2u);
	ASSERT_TRUE(Host->DestroyActor(Reloaded));
	EXPECT_EQ(Child->GetOwner(), nullptr);
	East->OnLevelHidden.Remove(HiddenHandle);
	East->GetLoadedLevel()->DestroyAllActors();
	EXPECT_TRUE(East->GetLoadedLevel()->GetActors().empty());
	EXPECT_TRUE(Host->ContainsActor(B));

	const FActorSpawnParameters InEast{.OverrideLevel = East->GetLoadedLevel()};
	auto* Remaining = Host->SpawnActor<APointLightActor>(InEast);
	ASSERT_NE(Remaining, nullptr);
	East->SetShouldBeVisible(false);
	Host->UpdateLevelStreaming();
	EXPECT_EQ(East->GetCurrentState(), EState::LoadedNotVisible);
	EXPECT_FALSE(Remaining->HasBegunPlay());
	EXPECT_FALSE(Remaining->GetLightComponent()->IsRegistered());
	EXPECT_EQ(Scene.Lights.size(), 1u);
	EXPECT_TRUE(B->HasBegunPlay());

	auto* MissingEntry = AddEntry("Missing", 0);
	EXPECT_TRUE(MissingEntry->SetWorldAsset(TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Missing))));
	ASSERT_TRUE(Await(*MissingEntry, EState::FailedToLoad));
	EXPECT_FALSE(MissingEntry->GetLastError().empty());
	EXPECT_TRUE(MissingEntry->SetWorldAsset(TSoftObjectPtr<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path))));
	EXPECT_TRUE(MissingEntry->GetLastError().empty());
	Host->UpdateLevelStreaming();
	EXPECT_EQ(MissingEntry->GetCurrentState(), EState::Loading);
	auto* Pending = Host->SpawnActor<FEndPlayTestActor>(FActorSpawnParameters{.OverrideLevel = B->GetLevel()});
	ASSERT_NE(Pending, nullptr);
	const auto PendingHistory = Pending->History;
	MarkObjectHierarchyAsGarbage(Pending);
	auto* Streamed = Host->SpawnActor<FEndPlayTestActor>(FActorSpawnParameters{.OverrideLevel = B->GetLevel()});
	auto* Persistent = Host->SpawnActor<FEndPlayTestActor>();
	ASSERT_TRUE(Streamed && Persistent);
	const auto StreamedHistory = Streamed->History;
	const auto PersistentHistory = Persistent->History;
	bool bHiddenDuringCleanup = false;
	const auto CleanupHandle = West->OnLevelHidden.AddLambda([&] {
		bHiddenDuringCleanup = true;
		EXPECT_TRUE(Host->IsShutdownRequested());
		EXPECT_EQ(StreamedHistory->Actor, std::vector{EEndPlayReason::RemovedFromWorld});
		EXPECT_TRUE(PersistentHistory->Actor.empty());
		EXPECT_TRUE(Host->HasBegunPlay());
	});
	Host->BeginTearingDown();
	Host->FlushLevelStreamingForShutdown();
	EXPECT_TRUE(PersistentHistory->Actor.empty());
	Host->EndPlay(EEndPlayReason::LevelTransition);
	Host->CleanupWorld();
	West->OnLevelHidden.Remove(CleanupHandle);
	EXPECT_TRUE(bHiddenDuringCleanup);
	EXPECT_EQ(PersistentHistory->Actor, std::vector{EEndPlayReason::LevelTransition});
	EXPECT_EQ(PersistentHistory->Component, PersistentHistory->Actor);
	EXPECT_EQ(StreamedHistory->Component, StreamedHistory->Actor);
	EXPECT_EQ(PendingHistory->Actor, std::vector{EEndPlayReason::RemovedFromWorld});
	EXPECT_EQ(PendingHistory->Component, PendingHistory->Actor);
	Host->Tick({.DeltaSeconds = 0});
	ProcessAsyncLoading();
	Host->UpdateLevelStreaming();
	EXPECT_TRUE(Host->GetLevels().empty());
	EXPECT_FALSE(MissingEntry->IsLevelLoaded());
	EXPECT_EQ(Scene.Lights.size(), 0u);
	EXPECT_EQ(Host->GetPhysicsScene().GetBodyCount(), 0u);
	Host.Reset();
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Path));
}
