#include "WorldSceneTestRenderer.h"
#include "World/WorldLevelTestAccess.h"
#include "Editor/ActorHierarchyChangeTestSupport.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Transactions/Transactor.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "DObject/Archive.h"
#include "DObject/OverridableManager.h"
#include "Actors/StaticMeshActor.h"
#include "Actors/CameraActor.h"
#include "Actors/PostProcessVolume.h"
#include "Actors/SplineMeshActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SplineComponent.h"
#include "Components/StaticMeshComponent.h"
#include "StaticMesh/StaticMesh.h"
#include "Materials/Material.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "DObject/PackageLinker.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/PackageCapture.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "Rendering/LightSceneProxy.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Templates/GuardValue.h"
#include "Transactions/Transaction.h"
#include <gtest/gtest.h>

namespace Durin
{
	// Observes creation, registration and teardown on the actual retained component.
	class FStructuralTestLight : public DLightComponent
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FStructuralTestLight, DLightComponent, FStructuralTestLight::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FStructuralTestLight)
	public:
		explicit FStructuralTestLight(const FObjectInitializer& Initializer = FObjectInitializer::Get()) : Super(Initializer)
		{ ++ConstructionCount; SetRelativeLocation({3.0, 0.0, 0.0}); }
		TWeakObjectPtr<DObject> Peer;
		inline static bool RejectRead = false;
		auto Serialize(FStructuredArchive::FRecord& Record) -> void override
		{
			auto& Ar = Record.GetArchive();
			Super::Serialize(Record);
			if (Ar.GetPurpose() != EArchivePurpose::EditableCopy && Ar.GetPurpose() != EArchivePurpose::Duplicate) return;
			auto* Value = Peer.Get();
			SerializeField(Record, {StaticClass()->GetQualifiedName(), "Peer", FArchiveLogicalTypeDescriptor::Object()}, Value);
			if (Ar.IsLoading())
			{
				if (RejectRead) Ar.SetError("Rejected test component");
				Peer = Value;
			}
		}
		auto OnComponentCreated() -> void override { Super::OnComponentCreated(); ++Created; CreatedLocation = GetWorldLocation(); if (CreationProbe) CreationProbe(*this); }
		auto OnComponentDestroyed() -> void override { Super::OnComponentDestroyed(); ++Destroyed; }
		auto OnRegister() -> void override { Super::OnRegister(); ++Registered; if (RegisterProbe) RegisterProbe(*this); }
		auto OnUnregister() -> void override { Super::OnUnregister(); ++Unregistered; if (UnregisterProbe) UnregisterProbe(*this); }
		auto InitializeComponent() -> void override { Super::InitializeComponent(); ++Initialized; }
		auto UninitializeComponent() -> void override { Super::UninitializeComponent(); ++Uninitialized; }
		auto PostLoad() -> void override { Super::PostLoad(); if (PostLoadProbe) PostLoadProbe(*this); }
		auto Modify(bool bAlwaysMarkDirty = true) -> bool override
		{
			const bool bRecorded = Super::Modify(bAlwaysMarkDirty);
			if (AfterModify) AfterModify();
			return bRecorded;
		}
		auto PostEditUndo() -> void override
		{
			if (BeforeAttachmentRestore) BeforeAttachmentRestore();
			Super::PostEditUndo();
		}
		std::function<void()> BeforeAttachmentRestore;
		std::function<void()> AfterModify;
		inline static uint32 ConstructionCount = 0;
		inline static std::function<void(FStructuralTestLight&)> PostLoadProbe;
		inline static std::function<void(FStructuralTestLight&)> CreationProbe;
		inline static std::function<void(FStructuralTestLight&)> RegisterProbe;
		inline static std::function<void(FStructuralTestLight&)> UnregisterProbe;
		uint32 Created = 0, Destroyed = 0, Registered = 0, Unregistered = 0, Initialized = 0, Uninitialized = 0;
		FVector3 CreatedLocation{0.0};
	protected:
		auto CreateSceneProxy(FLightSceneProxyDesc) const -> std::unique_ptr<FLightSceneProxy> override { return {}; }
	};
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FStructuralTestLight)

	class FSpawnTestLevel : public DLevel
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FSpawnTestLevel, DLevel, FSpawnTestLevel::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FSpawnTestLevel)
	public:
		explicit FSpawnTestLevel(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto Modify(bool bAlwaysMarkDirty) -> bool override
		{
			const bool bRecorded = Super::Modify(bAlwaysMarkDirty);
			if (AfterModify) AfterModify();
			return bRecorded;
		}
		std::function<void()> AfterModify;
	};
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FSpawnTestLevel)
}

namespace
{
	using namespace Durin;
	using namespace Durin;


	class FComponentTestScene final : public FSceneInterface
	{
	public:
		auto Release() -> void override {}
		auto AddPrimitive(DPrimitiveComponent* Value) -> void override { Primitives.insert(Value); }
		auto RemovePrimitive(DPrimitiveComponent* Value) -> void override { Primitives.erase(Value); }
		auto AddLight(DLightComponent* Value) -> void override { Lights[Value] = Value->GetWorldLocation(); }
		auto RemoveLight(DLightComponent* Value) -> void override { Lights.erase(Value); }
		auto UpdateReflectionCapture(const Durin::FReflectionCaptureProxy*,
			std::shared_ptr<const Durin::FReflectionCaptureProxy>) -> void override {}
		auto AddSkyLight(DSkyLightComponent*) -> void override {}
		auto RemoveSkyLight(DSkyLightComponent*) -> void override {}
		auto AddVolumetricCloud(DVolumetricCloudComponent*) -> void override {}
		auto RemoveVolumetricCloud(DVolumetricCloudComponent*) -> void override {}
		auto UpdateEnvironmentLighting() -> void override {}
		auto UpdatePrimitiveTransform(FPrimitiveComponentId, const FMatrix&) -> void override {}
		auto UpdatePrimitiveVisibility(FPrimitiveComponentId, bool) -> void override {}
		auto OnLevelAddedToWorld(FObjectKey) -> void override {}
		auto OnLevelRemovedFromWorld(FObjectKey) -> void override {}
		auto UpdateMaterialParameterCollection(std::shared_ptr<const FMaterialParameterCollectionSnapshot>) -> void override {}
		auto RemoveMaterialParameterCollection(FGuid) -> void override {}
		auto UpdatePrimitiveCustomData(FPrimitiveComponentId, FPrimitiveCustomData) -> void override {}
		auto UpdatePrimitiveInstances(FPrimitiveComponentId, FInstanceUpdateChangeSet) -> void override {}
		auto UpdateSplineMeshDynamicData(FPrimitiveComponentId, FSplineMeshRenderDynamicData) -> void override {}
		std::unordered_set<DPrimitiveComponent*> Primitives;
		std::unordered_map<DLightComponent*, FVector3> Lights;
	};

	struct FComponentFixture
	{
		FComponentFixture() : Transactions(Editor.GetTransactions())
		{
			World = Editor.GetWorld();
			Actor = World->SpawnActor<AStaticMeshActor>("Owner");
		}
		auto OpenMap(DPackage* Package) -> DLevel*
		{
			auto* Map = NewObject<DWorld>(Package, Package->GetPackagePathIdentity().GetPackageName(), EObjectFlags::Public);
			FWorldSceneTestRenderer MapRenderer(MapScene);
			if (!Editor.OpenMap(Map, &MapRenderer)) return nullptr;
			World = Map;
			return Map->GetPersistentLevel();
		}
		~FComponentFixture()
		{
			Editor.Shutdown();
		}
		FComponentTestScene Scene, MapScene;
		FWorldSceneTestRenderer Renderer{Scene};
		Tests::FActorEditorFixture Editor{&Renderer};
		DWorld* World = nullptr;
		AActor* Actor = nullptr;
		TStrongObjectPtr<DTransBuffer> Transactions;
	};
}

TEST(FComponentMutationTests, InitialNameReplaysWithCreationOnlyWhileItIsTheLatestEdit)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Parent = F.Actor->GetRootComponent();
	const auto Before = F.Transactions->GetQueueLength();
	FComponentCreation Creation;
	auto* Scene = Cast<DSceneComponent>(Editor->AddComponent(*F.Actor, DSceneComponent::StaticClass(), Parent, {false}, &Creation));
	ASSERT_TRUE(Scene);
	EXPECT_FALSE(F.Transactions->IsActive());
	ASSERT_TRUE(Editor->RenameComponent(*F.Actor, Scene, "KeyCamera", {false}, &Creation));
	EXPECT_EQ(F.Transactions->GetQueueLength(), Before + 1);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(F.Actor->OwnsComponent(Scene));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(F.Actor->IsInstanceComponent(Scene));
	EXPECT_EQ(Scene->GetAttachParent(), Parent);
	EXPECT_EQ(Scene->GetName(), "KeyCamera");
	ASSERT_TRUE(Editor->RenameComponent(*F.Actor, Scene, "Later", {false}));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Scene->GetName(), "KeyCamera");

	auto* Other = Editor->AddComponent(*F.Actor, DSceneComponent::StaticClass(), Scene, {false}, &Creation);
	ASSERT_TRUE(Other);
	const auto Original = Other->GetName();
	ASSERT_TRUE(Editor->RenameComponent(*F.Actor, Scene, "Independent", {false}));
	ASSERT_TRUE(Editor->RenameComponent(*F.Actor, Other, "Second", {false}, &Creation));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(F.Actor->OwnsComponent(Other));
	EXPECT_EQ(Other->GetName(), Original);
	EXPECT_EQ(Scene->GetName(), "Independent");
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Scene->GetName(), "KeyCamera");
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(F.Actor->OwnsComponent(Other));
}

TEST(FComponentMutationTests, ComponentClipboardIsASnapshotAndPastesUnderAnotherOwner)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Target = F.World->SpawnActor<AStaticMeshActor>("Destination");
	auto* Scene = Cast<DSceneComponent>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Source"));
	ASSERT_TRUE(Target && Scene);
	Scene->SetRelativeLocation({2, 3, 4});
	const auto Count = F.Transactions->GetQueueLength();
	DActorComponent* Sources[]{Scene};
	ASSERT_TRUE(Editor->CopyComponents(*F.Actor, Sources, {false}));
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count);
	Scene->SetRelativeLocation({7, 8, 9});
	ASSERT_TRUE(F.Actor->DestroyInstanceComponent(Scene));
	EXPECT_TRUE(Editor->PasteComponents(*Target, F.Actor->GetRootComponent(), {false}).empty());
	auto Parts = Editor->PasteComponents(*Target, nullptr, {false});
	ASSERT_EQ(Parts.size(), 1u);
	auto* Copy = Cast<DSceneComponent>(Parts.front());
	ASSERT_TRUE(Copy);
	EXPECT_EQ(Copy->GetOwner(), Target);
	EXPECT_EQ(Copy->GetAttachParent(), Target->GetRootComponent());
	EXPECT_EQ(Copy->GetRelativeLocation(), FVector3(2, 3, 4));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Target->OwnsComponent(Copy));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Target->OwnsComponent(Copy));
	EXPECT_EQ(Copy->GetAttachParent(), Target->GetRootComponent());
}

TEST(FComponentMutationTests, BatchEditsRespectExplicitSelectionAndReplayAsOneStep)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	auto Add = [&](DSceneComponent* Parent) {
		return Cast<FStructuralTestLight>(Editor->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), Parent, {false}));
	};
	auto* A = Add(F.Actor->GetRootComponent());
	auto* B = Add(F.Actor->GetRootComponent());
	auto* Child = Add(A);
	auto* Leaf = Add(Child);
	ASSERT_TRUE(A && B && Child && Leaf);
	auto* Target = Add(F.Actor->GetRootComponent());
	ASSERT_TRUE(Target);
	Child->Peer = B;
	B->Peer = Child;
	Child->SetRelativeLocation({2, 3, 4});
	Target->SetRelativeLocation({9, 8, 7});
	auto World = Leaf->GetWorldLocation();
	DActorComponent* Parts[]{Child, B, A, A};
	DActorComponent* Mixed[]{B, F.Actor->GetRootComponent()};
	ASSERT_TRUE(Editor->CopyComponents(*F.Actor, {Parts + 1, 1}, {false}));
	const auto Count = F.Transactions->GetQueueLength();
	EXPECT_FALSE(Editor->DeleteComponents(*F.Actor, Mixed, {false}));
	EXPECT_TRUE(Editor->DuplicateComponents(*F.Actor, Mixed, {false}).empty());
	EXPECT_FALSE(Editor->ReparentComponents(*F.Actor, Parts, Leaf, {false}));
	EXPECT_EQ(B->GetAttachParent(), F.Actor->GetRootComponent());
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count);
	ASSERT_TRUE(Editor->ReparentComponents(*F.Actor, Parts, Target, {false}));
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count + 1);
	EXPECT_EQ(Child->GetAttachParent(), A);
	EXPECT_EQ(A->GetAttachParent(), Target);
	EXPECT_EQ(B->GetAttachParent(), Target);
	EXPECT_EQ(Leaf->GetWorldLocation(), World);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(A->GetAttachParent(), F.Actor->GetRootComponent());
	EXPECT_EQ(B->GetAttachParent(), F.Actor->GetRootComponent());
	ASSERT_TRUE(F.Transactions->Redo());
	auto Copies = Editor->DuplicateComponents(*F.Actor, Parts, {false});
	ASSERT_EQ(Copies.size(), 3u);
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count + 2);
	auto* Clone = Cast<FStructuralTestLight>(Copies[1]);
	ASSERT_TRUE(Clone);
	EXPECT_EQ(Clone->GetAttachParent(), Copies[0]);
	EXPECT_EQ(Clone->Peer.Get(), Copies[2]);
	EXPECT_EQ(Cast<FStructuralTestLight>(Copies[2])->Peer.Get(), Clone);
	EXPECT_EQ(Cast<DSceneComponent>(Copies[0])->GetAttachParent(), Target);
	EXPECT_TRUE(Clone->GetAttachChildren().empty());
	ASSERT_TRUE(F.Transactions->Undo());
	for (auto* Copy : Copies) EXPECT_FALSE(F.Actor->OwnsComponent(Copy));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Clone->GetAttachParent(), Copies[0]);
	ASSERT_TRUE(Editor->DeleteComponents(*F.Actor, Parts, {false}));
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count + 3);
	for (auto* Part : Parts) EXPECT_FALSE(F.Actor->OwnsComponent(Part));
	EXPECT_FALSE(Leaf->GetAttachParent());
	EXPECT_EQ(Leaf->GetWorldLocation(), World);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Leaf->GetAttachParent(), Child);
	EXPECT_EQ(Child->GetAttachParent(), A);
	EXPECT_EQ(A->GetAttachParent(), Target);
	EXPECT_EQ(B->GetAttachParent(), Target);
	ASSERT_TRUE(F.Transactions->Redo());
	for (auto* Part : Parts) EXPECT_FALSE(F.Actor->OwnsComponent(Part));
	EXPECT_EQ(Editor->PasteComponents(*F.Actor, Target, {false}).size(), 1u);
}

TEST(FComponentMutationTests, ClipboardRebuildsOverlappingBranchesAndCrossReferencesAsOneEdit)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	auto Add = [&](DSceneComponent* Parent) {
		return Cast<FStructuralTestLight>(Editor->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), Parent, {false}));
	};
	auto* A = Add(F.Actor->GetRootComponent());
	auto* B = Add(F.Actor->GetRootComponent());
	auto* Child = Add(A);
	auto* Leaf = Add(Child);
	ASSERT_TRUE(A && B && Child && Leaf);
	B->Peer = Leaf;
	Leaf->Peer = B;
	Child->SetRelativeLocation({1, 2, 3});
	DActorComponent* Sources[]{Leaf, B, A, A};
	ASSERT_TRUE(Editor->CopyComponents(*F.Actor, Sources, {false}));
	ASSERT_FALSE(Editor->CopyComponents(*F.Actor, {}, {false}));
	B->Peer = nullptr;
	Child->SetRelativeLocation({4, 5, 6});
	const auto Count = F.Transactions->GetQueueLength();
	const auto Before = F.Actor->GetComponents();
	{
		const TGuardValue Reject(FStructuralTestLight::RejectRead, true);
		EXPECT_TRUE(Editor->PasteComponents(*F.Actor, B, {false}).empty());
	}
	EXPECT_EQ(F.Actor->GetComponents(), Before);
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count);
	auto Parts = Editor->PasteComponents(*F.Actor, B, {false});
	ASSERT_EQ(Parts.size(), 4u);
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count + 1);
	auto Check = [&] {
		for (auto* Part : Parts) ASSERT_TRUE(F.Actor->IsInstanceComponent(Part));
		EXPECT_EQ(Cast<DSceneComponent>(Parts[0])->GetAttachParent(), B);
		EXPECT_EQ(Cast<DSceneComponent>(Parts[1])->GetAttachParent(), B);
		EXPECT_EQ(Cast<DSceneComponent>(Parts[2])->GetAttachParent(), Parts[0]);
		EXPECT_EQ(Cast<DSceneComponent>(Parts[2])->GetRelativeLocation(), FVector3(1, 2, 3));
		EXPECT_EQ(Cast<DSceneComponent>(Parts[3])->GetAttachParent(), Parts[2]);
		EXPECT_EQ(Cast<FStructuralTestLight>(Parts[1])->Peer.Get(), Parts[3]);
		EXPECT_EQ(Cast<FStructuralTestLight>(Parts[3])->Peer.Get(), Parts[1]);
	};
	Check();
	ASSERT_TRUE(F.Transactions->Undo());
	for (auto* Part : Parts) EXPECT_FALSE(F.Actor->OwnsComponent(Part));
	ASSERT_TRUE(F.Transactions->Redo());
	Check();
	auto Again = Editor->PasteComponents(*F.Actor, A, {false});
	ASSERT_EQ(Again.size(), 4u);
	EXPECT_EQ(Cast<FStructuralTestLight>(Again[1])->Peer.Get(), Again[3]);
	EXPECT_NE(Again[3], Parts[3]);
}

TEST(FComponentMutationTests, RootPromotionRestoresNestedAndExternalAttachments)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	auto* External = F.World->SpawnActor<AStaticMeshActor>("External")->GetRootComponent();
	auto* Root = F.Actor->GetRootComponent();
	auto* Middle = Cast<DSceneComponent>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Middle"));
	auto* Child = Cast<DSceneComponent>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	ASSERT_TRUE(Middle && Child);
	ASSERT_TRUE(Root->AttachToComponent(External, EAttachmentTransformRule::KeepRelative));
	ASSERT_TRUE(Child->AttachToComponent(Middle, EAttachmentTransformRule::KeepRelative));
	Root->SetWorldLocation({10, 0, 0});
	Middle->SetRelativeLocation({4, 0, 0});
	Child->SetRelativeLocation({2, 0, 0});
	auto Check = [&](bool Promoted) {
		EXPECT_EQ(F.Actor->GetRootComponent(), Promoted ? Child : Root);
		EXPECT_EQ(Root->GetAttachParent(), Promoted ? Child : External);
		EXPECT_EQ(Middle->GetAttachParent(), Root);
		EXPECT_EQ(Child->GetAttachParent(), Promoted ? External : Middle);
		EXPECT_EQ(Root->GetWorldLocation(), FVector3(10, 0, 0));
		EXPECT_EQ(Child->GetWorldLocation(), FVector3(16, 0, 0));
	};
	Check(false);
	const auto Count = F.Transactions->GetQueueLength();
	EXPECT_FALSE(Editor->MakeComponentRoot(*F.Actor, Root, {false}));
	EXPECT_FALSE(Editor->MakeComponentRoot(*F.Actor, External, {false}));
	EXPECT_FALSE(Editor->MakeComponentRoot(*F.Actor, Child, {true}));
	ASSERT_TRUE(Editor->MakeComponentRoot(*F.Actor, Child, {false}));
	Check(true);
	EXPECT_EQ(F.Transactions->GetQueueLength(), Count + 1);
	ASSERT_TRUE(F.Transactions->Undo());
	Check(false);
	ASSERT_TRUE(F.Transactions->Redo());
	Check(true);
}

TEST(FComponentMutationTests, MembershipEditsCompleteAfterOwnerRecordingIsCanceled)
{
	FComponentFixture F;
	const auto Directory = Testing::CreateTestFixtureDirectory("CancelComponentMembership");
	Testing::RegisterMountPointForTests("/CancelComponentMembership/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CancelComponentMembership/Level", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	auto* Level = F.OpenMap(Package.Get());
	ASSERT_NE(Level, nullptr);
	auto* Actor = Level->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Root = Cast<FStructuralTestLight>(Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Root"));
	ASSERT_TRUE(Root);
	ASSERT_EQ(Actor->GetRootComponent(), Root);

	auto* Editor = F.Editor.GetActorEditor();
	const auto EditWithCancellation = [&](auto Edit) {
		Package->ClearDirty();
		bool bCanceled = false;
		// Owner.Modify(false) also captures its root before changing component membership.
		Root->AfterModify = [&] {
			ASSERT_TRUE(F.Transactions->IsActive());
			F.Transactions->Cancel();
			bCanceled = true;
		};
		auto Result = Edit();
		Root->AfterModify = {};
		EXPECT_TRUE(bCanceled);
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_FALSE(F.Transactions->IsActive());
		EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
		return Result;
	};

	auto* Added = EditWithCancellation([&] { return Editor->AddComponent(*Actor, DSceneComponent::StaticClass(), Root, {false}); });
	ASSERT_TRUE(Added);
	EXPECT_TRUE(Actor->IsInstanceComponent(Added));
	EXPECT_TRUE(Added->IsRegistered());
	auto* Copy = EditWithCancellation([&] { return Editor->DuplicateComponent(*Actor, Added, {false}); });
	ASSERT_TRUE(Copy);
	ASSERT_NE(Copy, Added);
	EXPECT_TRUE(Actor->IsInstanceComponent(Copy));
	EXPECT_TRUE(Copy->IsRegistered());
	EXPECT_TRUE(EditWithCancellation([&] { return Editor->DeleteComponent(*Actor, Copy, {false}); }));
	EXPECT_FALSE(Actor->IsInstanceComponent(Copy));
	EXPECT_FALSE(Actor->OwnsComponent(Copy));
	EXPECT_TRUE(Actor->IsInstanceComponent(Added));
}

TEST(FActorMutationTests, CancellationAfterLevelCaptureStillPublishesSpawnedActor)
{
	FComponentFixture F;
	const auto Directory = Testing::CreateTestFixtureDirectory("CancelDuringSpawn");
	Testing::RegisterMountPointForTests("/CancelDuringSpawn/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CancelDuringSpawn/Level", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	auto* Level = NewObject<FSpawnTestLevel>(Package.Get(), "Level");
	FWorldLevelTestAccess::Attach(*F.World, Level);
	const std::shared_ptr<void> Detach(nullptr, [&](void*) {
		Level->DestroyAllActors();
		FWorldLevelTestAccess::Detach(*F.World, Level);
	});
	ASSERT_TRUE(F.World->SetCurrentLevel(Level));
	Package->ClearDirty();
	ASSERT_FALSE(Package->IsDirty());

	bool bCanceled = false;
	Level->AfterModify = [&] {
		ASSERT_TRUE(F.Transactions->IsActive());
		EXPECT_EQ(Level->FindActorByName("Spawned"), nullptr);
		F.Transactions->Cancel();
		bCanceled = true;
	};
	auto* Actor = F.Editor.GetActorEditor()->SpawnActor(*Level, AStaticMeshActor::StaticClass(), "Spawned", {}, {false});
	Level->AfterModify = {};
	EXPECT_TRUE(bCanceled);
	ASSERT_NE(Actor, nullptr);
	EXPECT_EQ(Level->FindActorByName("Spawned"), Actor);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(F.Transactions->IsActive());
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
}

TEST(FActorMutationTests, EveryConstructibleActorClassRetainsIdentityAcrossUndoRedoAndCollection)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	for (DClass* Class : GetDerivedClasses(AActor::StaticClass(), true))
	{
		if (!CanConstructObjectOfClass(Class, AActor::StaticClass())) continue;
		SCOPED_TRACE(Class->GetName());
		const auto Added = F.Editor.GetActorEditor()->SpawnActor(*Level, Class, FName(), FTransform{}, {false});
		ASSERT_TRUE(Added);
		auto* Actor = Added;
		const FObjectKey ActorKey(Actor);
		const auto Components = Actor->GetComponentsSnapshot();
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_FALSE(Level->ContainsActor(Actor));
		EXPECT_TRUE(Actor->HasAnyObjectFlags(EObjectFlags::Transient));
		for (const auto& Component : Components) EXPECT_FALSE(Component->IsRegistered());
		CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(ActorKey.ResolveObjectPtr(), Actor);
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_TRUE(Level->ContainsActor(Actor));
		EXPECT_EQ(Actor->GetComponentsSnapshot(), Components);
		EXPECT_TRUE(Actor->PrimaryActorTick.IsTickFunctionRegistered());
		for (const auto& Component : Components) EXPECT_TRUE(Component->IsRegistered());
		AActor* Source = Actor;
		const auto Copies = F.Editor.GetActorEditor()->DuplicateActors(*Level, {&Source, 1}, {false});
		ASSERT_FALSE(Copies.empty());
		ASSERT_EQ(Copies.size(), 1u);
		EXPECT_EQ(Copies.front()->GetClass(), Class);
		EXPECT_NE(Copies.front().Get(), Actor);
		ASSERT_TRUE(F.Transactions->Undo());
		ASSERT_TRUE(F.Transactions->Undo());
	}
}

TEST(FActorMutationTests, DeletionRestoresEarlierPropertyHistoryExternalAttachmentsAndRenderState)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Actor = Level->SpawnActor<AStaticMeshActor>("Child");
	ASSERT_TRUE(Actor->AttachToActor(F.Actor, EAttachmentTransformRule::KeepRelative));
	auto* Light = static_cast<FStructuralTestLight*>(Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Light"));
	auto* Grandchild = Level->SpawnActor<AStaticMeshActor>("Grandchild");
	ASSERT_TRUE(Grandchild->GetRootComponent()->AttachToComponent(Light, EAttachmentTransformRule::KeepRelative));
	{
		Durin::FScopedTransaction Transaction("test", "Edit actor before delete", nullptr);
		(void)Actor->GetRootComponent()->Modify();
		Actor->GetRootComponent()->SetRelativeLocation({9.0, 0.0, 0.0});
	}
	const auto Before = Grandchild->GetActorTransform().Translation;
	AActor* Target = Actor;
	ASSERT_TRUE(F.Editor.GetActorEditor()->DestroyActors(*Level, {&Target, 1}, {false}));
	EXPECT_EQ(Actor->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Grandchild->GetRootComponent()->GetAttachParent(), nullptr);
	EXPECT_EQ(Grandchild->GetActorTransform().Translation, Before);
	EXPECT_FALSE(F.Scene.Lights.contains(Light));
	EXPECT_FALSE(Light->GetPrimaryComponentTick().IsTickFunctionRegistered());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Level->FindActorByName("Child"), Actor);
	EXPECT_EQ(Actor->GetAttachParentActor(), F.Actor);
	EXPECT_EQ(Grandchild->GetRootComponent()->GetAttachParent(), Light);
	EXPECT_EQ(Grandchild->GetActorTransform().Translation, Before);
	EXPECT_EQ(F.Scene.Lights.at(Light), Light->GetWorldLocation());
	EXPECT_EQ(Light->Initialized, 1u);
	EXPECT_EQ(Light->Uninitialized, 0u);
	EXPECT_EQ(Light->Created, 1u);
	EXPECT_EQ(Light->Destroyed, 0u);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Actor->GetActorTransform().Translation, FVector3(0.0));
	ASSERT_TRUE(F.Transactions->Redo());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_FALSE(Level->ContainsActor(Actor));
}

TEST(FActorMutationTests, MixedBatchDeletionRestoresActorOrderAndRegistration)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* First = Level->SpawnActor<ACameraActor>("CameraA");
	auto* Second = Level->SpawnActor<ACameraActor>("CameraB");
	ASSERT_TRUE(First && Second);
	First->GetRootComponent()->UnregisterComponent();
	ASSERT_TRUE(Second->AttachToActor(First, EAttachmentTransformRule::KeepRelative));
	const auto Order = Level->GetActors();
	std::array<AActor*, 2> Targets{First, F.Actor};
	ASSERT_TRUE(F.Editor.GetActorEditor()->DestroyActors(*Level, Targets, {false}));
	EXPECT_FALSE(Level->ContainsActor(First));
	EXPECT_EQ(Second->GetAttachParentActor(), nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Level->GetActors(), Order);
	EXPECT_TRUE(Level->ContainsActor(First));
	EXPECT_EQ(Second->GetAttachParentActor(), First);
	EXPECT_TRUE(First->GetRootComponent()->IsRegistered());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_FALSE(Level->ContainsActor(First));
}

TEST(FActorMutationTests, ImportReplaysNativeCyclesAndRebuildsSplineAfterSourceCollection)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Child = Level->SpawnActor<ASplineMeshActor>("Spline");
	auto* Parent = F.Actor;
	const auto Directory = Testing::CreateTestFixtureDirectory("ActorImport");
	Testing::RegisterMountPointForTests("/ActorImport/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ActorImport/Mesh", Path));
	auto* Package = CreatePackage(Path);
	TStrongObjectPtr<DStaticMesh> Mesh(DStaticMesh::CreateDebugTriangle(Package));
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>(Package, "SharedMaterial"));
	auto* Surface = Cast<AStaticMeshActor>(Parent)->GetStaticMeshComponent();
	Surface->SetStaticMesh(Mesh.Get());
	ASSERT_TRUE(Surface->SetMaterial(Material.Get()));
	Child->SetPathMesh(Mesh.Get());
	Parent->GetRootComponent()->SetWorldLocation({11, 0, 0});
	ASSERT_TRUE(Child->AttachToActor(Parent, EAttachmentTransformRule::KeepRelative));
	Child->GetRootComponent()->SetRelativeLocation({7, 0, 0});
	ASSERT_TRUE(Child->GetSplineComponent()->SetSplinePoints({FSplinePoint({0, 0, 0}), FSplinePoint({27, 0, 0})}));
	auto* Light = Cast<FStructuralTestLight>(Child->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Light"));
	auto* Other = Cast<FStructuralTestLight>(Parent->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Other"));
	ASSERT_TRUE(Light && Other);
	ASSERT_TRUE(FOverridableManager::OverrideProperty(*Child,
		{FAuthoredOverridePathToken::Field(AActor::StaticClass()->GetQualifiedName(), FName("bHidden"))}));
	Child->SetActorHiddenInGame(true);
	Light->Peer = Parent;
	Other->Peer = Child;
	const auto Guid = Child->GetActorGuid();
	TWeakObjectPtr<AActor> Original(Child);
	AActor* Selection[] = {Child, Parent};
	auto* Editor = F.Editor.GetActorEditor();
	ASSERT_TRUE(Editor->CopyActors(*Level, Selection, {false}));
	FOverridableManager::ResetOverriddenProperties(*Child);
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	ASSERT_TRUE(Level->DestroyActor(Child));
	ASSERT_TRUE(Level->DestroyActor(Parent));
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Original.Get());

	auto Result = Editor->PasteActors(*Level, {false});
	ASSERT_EQ(Result.size(), 2u);
	auto* Spline = Cast<ASplineMeshActor>(Result[0].Get());
	ASSERT_TRUE(Spline);
	const auto CopyGuid = Spline->GetActorGuid();
	EXPECT_TRUE(CopyGuid.IsValid());
	EXPECT_NE(CopyGuid, Guid);
	EXPECT_TRUE(Spline->IsHidden());
	EXPECT_EQ(Spline->GetAttachParentActor(), Result[1].Get());
	EXPECT_EQ(Spline->GetActorTransform().Translation, FVector3(18, 0, 0));
	EXPECT_EQ(Spline->GetSplineComponent()->GetLocalSplineLength(), 27);
	EXPECT_EQ(Spline->GetConstructionGeneration(), 1u);
	EXPECT_EQ(Spline->GetPathMesh(), Mesh.Get());
	EXPECT_EQ(Cast<AStaticMeshActor>(Result[1].Get())->GetStaticMeshComponent()->GetMaterial(), Material.Get());
	EXPECT_TRUE(FOverridableManager::HasOverriddenProperties(*Spline));
	EXPECT_EQ(std::ranges::count_if(Spline->GetComponents(), [](const auto& Component) {
		return Component->GetCreationMethod() == EComponentCreationMethod::Generated;
	}), 1);
	for (size_t Index = 0; Index < Result.size(); ++Index)
	{
		auto* Actor = Result[Index].Get();
		ASSERT_EQ(Actor->GetInstanceComponents().size(), 1u);
		auto* Component = Cast<FStructuralTestLight>(Actor->GetInstanceComponents().front().Get());
		ASSERT_TRUE(Component);
		EXPECT_EQ(Component->Peer.Get(), Result[1 - Index].Get());
		EXPECT_EQ(Component->GetOwner(), Actor);
		EXPECT_EQ(Component->GetAttachParent(), Actor->GetRootComponent());
		EXPECT_TRUE(Component->IsRegistered());
	}
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Level->ContainsActor(Spline));
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Spline->GetAttachParentActor(), Result[1].Get());
	EXPECT_TRUE(Spline->GetRootComponent()->IsRegistered());
	EXPECT_EQ(Spline->GetActorGuid(), CopyGuid);
	EXPECT_EQ(Level->FindActorByName(Spline->GetFName()), Spline);
	EXPECT_TRUE(F.Scene.Lights.contains(Cast<FStructuralTestLight>(Spline->GetInstanceComponents().front().Get())));
}

TEST(FActorMutationTests, PostProcessVolumeDuplicationAndDeletionRestoreRegistration)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Editor = F.Editor.GetActorEditor();
	auto* Source = Cast<APostProcessVolume>(Editor->SpawnActor(*Level, APostProcessVolume::StaticClass(), "Volume", {}, {false}));
	ASSERT_TRUE(Source);
	Source->SetUnbound(true);
	Source->BlendWeight = .5f;
	Source->Settings.bOverride_ExposureEV = true;
	Source->Settings.ExposureEV = 4.f;
	const auto Exposure = [&] {
		FSceneView View;
		F.World->AddPostProcessingSettings({1000., 0., 0.}, View);
		return View.Settings.PostProcess.ExposureEV;
	};
	EXPECT_EQ(Exposure(), 2.f);
	AActor* Selection[] = {Source};
	const auto Copies = Editor->DuplicateActors(*Level, Selection, {false});
	ASSERT_EQ(Copies.size(), 1u);
	auto* Clone = Cast<APostProcessVolume>(Copies.front().Get());
	ASSERT_TRUE(Clone);
	const auto Guid = Clone->GetActorGuid();
	EXPECT_NE(Guid, Source->GetActorGuid());
	EXPECT_NE(Clone->GetBox(), Source->GetBox());
	EXPECT_EQ(Exposure(), 3.f);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Exposure(), 2.f);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Clone->GetActorGuid(), Guid);
	EXPECT_EQ(Exposure(), 3.f);
	AActor* Both[] = {Source, Clone};
	ASSERT_TRUE(Editor->DestroyActors(*Level, Both, {false}));
	EXPECT_EQ(Exposure(), 0.f);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Exposure(), 3.f);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Exposure(), 0.f);
}

TEST(FActorMutationTests, ImportSeparatesBoundaryParentsFromRequiredReferences)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Editor = F.Editor.GetActorEditor();
	auto* Child = Level->SpawnActor<AStaticMeshActor>("Child");
	F.Actor->GetRootComponent()->SetWorldLocation({5, 0, 0});
	auto* External = Cast<DSceneComponent>(Child->AddInstanceComponent(DSceneComponent::StaticClass(), "Boundary"));
	ASSERT_TRUE(External->AttachToComponent(F.Actor->GetRootComponent(), EAttachmentTransformRule::KeepWorld));
	ASSERT_TRUE(Child->AttachToActor(F.Actor, EAttachmentTransformRule::KeepWorld));
	Child->GetRootComponent()->SetWorldLocation({9, 0, 0});
	AActor* Selection[] = {F.Actor, Child};
	auto Result = Editor->DuplicateActors(*Level, Selection, {false});
	ASSERT_EQ(Result.size(), 2u);
	EXPECT_EQ(Result[1]->GetAttachParentActor(), Result[0].Get());
	EXPECT_NE(Result[1]->GetActorLabel(), Child->GetActorLabel());
	auto* Detached = Cast<DSceneComponent>(Result[1]->GetInstanceComponents().front().Get());
	EXPECT_FALSE(Detached->GetAttachParent());
	EXPECT_EQ(Detached->GetWorldLocation(), FVector3(0));
	ASSERT_TRUE(Editor->CopyActors(*Level, std::span(Selection).last(1), {false}));
	Result = Editor->PasteActors(*Level, {false});
	ASSERT_EQ(Result.size(), 1u);
	EXPECT_EQ(Result.front()->GetAttachParentActor(), F.Actor);
	ASSERT_TRUE(Level->DestroyActor(F.Actor));
	Result = Editor->PasteActors(*Level, {false});
	ASSERT_EQ(Result.size(), 1u);
	EXPECT_FALSE(Result.front()->GetAttachParentActor());
	EXPECT_EQ(Result.front()->GetActorTransform().Translation, FVector3(9, 0, 0));
}

TEST(FActorMutationTests, ImportRejectsForeignInnersAndDiscardsFailedCandidates)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Light = Cast<FStructuralTestLight>(F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Light"));
	auto* Other = Level->SpawnActor<AStaticMeshActor>("Other");
	AActor* Selection[] = {Other, F.Actor};
	Light->Peer = Other->GetRootComponent();
	auto* Editor = F.Editor.GetActorEditor();
	EXPECT_FALSE(Editor->CopyActors(*Level, Selection, {false}));
	Light->Peer = Other;
	ASSERT_TRUE(Editor->CopyActors(*Level, std::span(Selection).last(1), {false}));
	ASSERT_TRUE(Level->DestroyActor(Other));
	EXPECT_TRUE(Editor->PasteActors(*Level, {false}).empty());
	Light->Peer = nullptr;
	const auto Before = Level->GetActors();
	const auto Name = Level->MakeUniqueActorName(F.Actor->GetFName());
	const auto History = F.Transactions->GetUndoContext().TransactionId;
	const TGuardValue Reject(FStructuralTestLight::RejectRead, true);
	EXPECT_TRUE(Editor->DuplicateActors(*Level, std::span(Selection).last(1), {false}).empty());
	EXPECT_EQ(Level->GetActors(), Before);
	EXPECT_EQ(Level->MakeUniqueActorName(F.Actor->GetFName()), Name);
	EXPECT_EQ(F.Transactions->GetUndoContext().TransactionId, History);
}

TEST(FActorMutationTests, DuplicationKeepsInternalChildrenAndDetachesNonRootExternalChildrenInWorldSpace)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Source = Level->SpawnActor<AStaticMeshActor>("Source");
	auto* External = Cast<DSceneComponent>(Source->AddInstanceComponent(DSceneComponent::StaticClass(), "External"));
	auto* Inner = Cast<DSceneComponent>(Source->AddInstanceComponent(DSceneComponent::StaticClass(), "Inner"));
	ASSERT_TRUE(External && Inner);
	ASSERT_TRUE(External->AttachToComponent(F.Actor->GetRootComponent(), EAttachmentTransformRule::KeepRelative));
	ASSERT_TRUE(Inner->AttachToComponent(External, EAttachmentTransformRule::KeepRelative));
	External->SetWorldLocation({17, 4, 9});
	Inner->SetRelativeLocation({3, 2, 1});
	const auto Location = Inner->GetWorldLocation();
	AActor* Sources[] = {Source, F.Actor};
	const auto Copies = F.Editor.GetActorEditor()->DuplicateActors(*Level, Sources, {false});
	ASSERT_EQ(Copies.size(), 2u);
	const auto& Components = Copies.front()->GetInstanceComponents();
	ASSERT_EQ(Components.size(), 2u);
	auto* ExternalCopy = Cast<DSceneComponent>(Components[0].Get());
	auto* InnerCopy = Cast<DSceneComponent>(Components[1].Get());
	ASSERT_TRUE(ExternalCopy && InnerCopy);
	auto Check = [&] {
		EXPECT_EQ(External->GetAttachParent(), F.Actor->GetRootComponent());
		EXPECT_EQ(ExternalCopy->GetAttachParent(), nullptr);
		EXPECT_EQ(ExternalCopy->GetWorldLocation(), External->GetWorldLocation());
		EXPECT_EQ(InnerCopy->GetAttachParent(), ExternalCopy);
		EXPECT_EQ(InnerCopy->GetWorldLocation(), Location);
	};
	Check();
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Level->ContainsActor(Copies.front().Get()));
	ASSERT_TRUE(F.Transactions->Redo());
	Check();
}

TEST(FActorMutationTests, CancellationDuringFirstCopyPublicationStillPublishesAndAttachesRemainingCopy)
{
	FComponentFixture F;
	const auto Directory = Testing::CreateTestFixtureDirectory("CancelDuringDuplication");
	Testing::RegisterMountPointForTests("/CancelDuringDuplication/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CancelDuringDuplication/Level", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	auto* Level = F.OpenMap(Package.Get());
	ASSERT_NE(Level, nullptr);
	auto* Parent = Level->SpawnActor<AStaticMeshActor>("Parent");
	auto* Child = Level->SpawnActor<AStaticMeshActor>("Child");
	ASSERT_TRUE(Parent && Child);
	ASSERT_TRUE(Child->AttachToActor(Parent, EAttachmentTransformRule::KeepWorld));
	const auto OriginalCount = Level->GetActors().size();
	Package->ClearDirty();
	ASSERT_FALSE(Package->IsDirty());

	AActor* FirstCopy = nullptr;
	const auto Handle = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda([&](DLevel& Changed, Durin::FActorHierarchyChange) {
		if (&Changed == Level && !FirstCopy && Level->GetActors().size() == OriginalCount + 1)
		{
			FirstCopy = Level->GetActors().back().Get();
			EXPECT_TRUE(F.Transactions->IsActive());
			F.Transactions->Cancel();
		}
	});
	AActor* Sources[] = {Child, Parent};
	const auto Copies = F.Editor.GetActorEditor()->DuplicateActors(*Level, Sources, {false});
	FEditorSupportDelegates::ActorHierarchyChanged.Remove(Handle);

	ASSERT_NE(FirstCopy, nullptr);
	ASSERT_EQ(Copies.size(), 2u);
	EXPECT_EQ(Copies[0].Get(), FirstCopy);
	EXPECT_EQ(Level->GetActors().size(), OriginalCount + 2);
	EXPECT_TRUE(Level->ContainsActor(Copies[0].Get()));
	EXPECT_TRUE(Level->ContainsActor(Copies[1].Get()));
	EXPECT_EQ(Copies[0]->GetAttachParentActor(), Copies[1].Get());
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(F.Transactions->IsActive());
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
}

TEST(FActorMutationTests, SingleActorDuplicationRestoresItsExternalParentAndRootlessActorsAreAdmitted)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Source = Level->SpawnActor<AStaticMeshActor>("Attached");
	ASSERT_TRUE(Source->AttachToActor(F.Actor, EAttachmentTransformRule::KeepRelative));
	AActor* Target = Source;
	const auto Duplicated = F.Editor.GetActorEditor()->DuplicateActors(*Level, {&Target, 1}, {false});
	ASSERT_FALSE(Duplicated.empty());
	auto* Copy = Duplicated.front().Get();
	EXPECT_EQ(Copy->GetAttachParentActor(), F.Actor);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Copy->GetAttachParentActor(), nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Copy->GetAttachParentActor(), F.Actor);
	const auto Rootless = F.Editor.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), "Rootless", FTransform{}, {false});
	ASSERT_TRUE(Rootless);
	EXPECT_EQ(Rootless->GetRootComponent(), nullptr);
	ASSERT_TRUE(F.Transactions->Undo());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Level->ContainsActor(Rootless));
}

TEST(FActorMutationTests, UnpublishedActorReservesItsNameThroughBatchUndo)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Other = Level->SpawnActor<AActor>("Other");
	std::array<AActor*, 2> Targets{F.Actor, Other};
	ASSERT_TRUE(F.Editor.GetActorEditor()->DestroyActors(*Level, Targets, {false}));
	auto* Conflict = Level->SpawnActor<AActor>(Other->GetFName());
	ASSERT_NE(Conflict, nullptr);
	EXPECT_NE(Conflict->GetFName(), Other->GetFName());
	const auto PreviousName = Conflict->GetFName();
	Conflict->Rename(Other->GetFName());
	EXPECT_EQ(Conflict->GetFName(), PreviousName);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(Level->ContainsActor(F.Actor));
	EXPECT_TRUE(Level->ContainsActor(Other));
}

TEST(FActorMutationTests, CancellationDuringFirstDetachStillDetachesBothChildrenAndRemovesActor)
{
	FComponentFixture F;
	const auto Directory = Testing::CreateTestFixtureDirectory("CancelDuringActorRemoval");
	Testing::RegisterMountPointForTests("/CancelDuringActorRemoval/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CancelDuringActorRemoval/Level", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	auto* Level = F.OpenMap(Package.Get());
	ASSERT_NE(Level, nullptr);
	AActor* Target = Level->SpawnActor<AStaticMeshActor>("Target");
	auto* First = Level->SpawnActor<AStaticMeshActor>("FirstChild");
	auto* Second = Level->SpawnActor<AStaticMeshActor>("SecondChild");
	ASSERT_TRUE(Target && First && Second);
	ASSERT_TRUE(First->AttachToActor(Target, EAttachmentTransformRule::KeepWorld));
	ASSERT_TRUE(Second->AttachToActor(Target, EAttachmentTransformRule::KeepWorld));
	Package->ClearDirty();
	ASSERT_FALSE(Package->IsDirty());
	FScopedTransaction Outer("Cancel during removal");
	ASSERT_TRUE(Outer.IsOutstanding());
	bool bCanceled = false;
	auto Handle = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda([&](DLevel& Changed, Durin::FActorHierarchyChange) {
		if (&Changed == Level && !bCanceled)
		{
			EXPECT_EQ(First->GetAttachParentActor(), nullptr);
			EXPECT_EQ(Second->GetAttachParentActor(), Target);
			Outer.Cancel();
			bCanceled = true;
		}
	});
	const bool Removed = F.Editor.GetActorEditor()->DestroyActors(*Level, {&Target, 1}, {false});
	FEditorSupportDelegates::ActorHierarchyChanged.Remove(Handle);
	EXPECT_TRUE(bCanceled);
	EXPECT_TRUE(Removed);
	EXPECT_EQ(First->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Second->GetAttachParentActor(), nullptr);
	EXPECT_FALSE(Level->ContainsActor(Target));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(F.Transactions->IsActive());
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
}

TEST(FActorMutationTests, UndoRestoresActorDespiteConflictingExternalAttachment)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Other = Level->SpawnActor<AStaticMeshActor>("Other");
	auto* ExternalChild = static_cast<DSceneComponent*>(Other->AddInstanceComponent(DSceneComponent::StaticClass(), "ExternalChild"));
	auto* Internal = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Internal"));
	ASSERT_TRUE(F.Actor->AttachToActor(Other, EAttachmentTransformRule::KeepRelative));
	ASSERT_TRUE(ExternalChild->AttachToComponent(Internal, EAttachmentTransformRule::KeepRelative));
	AActor* Target = F.Actor;
	ASSERT_TRUE(F.Editor.GetActorEditor()->DestroyActors(*Level, {&Target, 1}, {false}));
	ASSERT_TRUE(Other->GetRootComponent()->AttachToComponent(ExternalChild, EAttachmentTransformRule::KeepWorld));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(Level->ContainsActor(F.Actor));
	EXPECT_EQ(Other->GetRootComponent()->GetAttachParent(), ExternalChild);
	EXPECT_FALSE(ExternalChild->IsAttachedTo(ExternalChild));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_FALSE(Level->ContainsActor(F.Actor));
}

TEST(FActorMutationTests, ReversingAnAttachmentRestoresBothDirectionsAcrossRecordOrder)
{
	FComponentFixture F;
	auto* First = F.Actor->GetRootComponent();
	auto* Second = F.World->GetCurrentLevel()->SpawnActor<AStaticMeshActor>("Second")->GetRootComponent();
	ASSERT_TRUE(Second->AttachToComponent(First, EAttachmentTransformRule::KeepRelative));
	{
		FScopedTransaction Scope("Reverse attachment");
		ASSERT_TRUE(First->Modify());
		ASSERT_TRUE(Second->Modify());
		ASSERT_TRUE(Second->DetachFromComponent());
		ASSERT_TRUE(First->AttachToComponent(Second, EAttachmentTransformRule::KeepRelative));
	}
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(First->GetAttachParent(), nullptr);
	EXPECT_EQ(Second->GetAttachParent(), First);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(First->GetAttachParent(), Second);
	EXPECT_EQ(Second->GetAttachParent(), nullptr);
}

TEST(FActorMutationTests, UndoRenameDisplacesTheActorUsingTheHistoricalName)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	const auto Before = F.Actor->GetFName();
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameActor(*Level, F.Actor, "Renamed", {false}));
	const auto Head = F.Transactions->GetUndoContext().TransactionId;
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameActor(*Level, F.Actor, "Renamed", {false}));
	EXPECT_EQ(F.Transactions->GetUndoContext().TransactionId, Head);
	auto* Conflict = Level->SpawnActor<AActor>(Before);
	ASSERT_NE(Conflict, nullptr);
	const FObjectKey OriginalKey(F.Actor);
	const FObjectKey ConflictKey(Conflict);
	ASSERT_NE(OriginalKey, ConflictKey);
	ASSERT_TRUE(F.Transactions->Undo());
	const auto DisplacedName = Conflict->GetFName();
	EXPECT_NE(DisplacedName, Before);
	EXPECT_EQ(Level->FindActorByName(DisplacedName), Conflict);
	EXPECT_EQ(Level->FindActorByName(Before), OriginalKey.ResolveObjectPtr());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Level->FindActorByName("Renamed"), OriginalKey.ResolveObjectPtr());
	EXPECT_EQ(Level->FindActorByName(DisplacedName), ConflictKey.ResolveObjectPtr());
}

TEST(FActorMutationTests, RejectionIsAtomicAndHistoryDiscardCollectsInactiveActorGraphs)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	FTransBufferTestAccess::SetHistoryBusy(*F.Transactions.Get(), true);
	const auto Count = Level->GetActors().size();
	EXPECT_FALSE(F.Editor.GetActorEditor()->SpawnActor(*Level, AStaticMeshActor::StaticClass(), "Blocked", FTransform{}, {false}));
	EXPECT_EQ(Level->GetActors().size(), Count);
	FTransBufferTestAccess::SetHistoryBusy(*F.Transactions.Get(), false);
	std::array<AActor*, 2> Invalid{F.Actor, F.Actor};
	EXPECT_FALSE(F.Editor.GetActorEditor()->DestroyActors(*Level, Invalid, {false}));
	EXPECT_TRUE(F.Editor.GetActorEditor()->DuplicateActors(*Level, Invalid, {false}).empty());
	EXPECT_FALSE(F.Editor.GetActorEditor()->RenameActor(*Level, F.Actor, "ReadOnly", {true}));
	const auto Added = F.Editor.GetActorEditor()->SpawnActor(*Level, AStaticMeshActor::StaticClass(), "Disposable", FTransform{}, {false});
	ASSERT_TRUE(Added);
	TWeakObjectPtr<AActor> Weak(Added);
	ASSERT_TRUE(F.Transactions->Undo());
	F.Transactions->Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Weak.Get(), nullptr);
}

TEST(FActorMutationTests, MixedSynchronousEditsJoinOuterTransactionAndReplayInOrder)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Editor = F.Editor.GetActorEditor();
	const auto Outer = F.Transactions->Begin("test", "Build actor hierarchy");
	ASSERT_GE(Outer, 0);
	const auto Spawned = Editor->SpawnActor(*Level, ACameraActor::StaticClass(), "Grouped", {}, {false});
	ASSERT_TRUE(Spawned);
	auto* Actor = Spawned;
	ASSERT_TRUE(Editor->RenameActor(*Level, Actor, "GroupedRenamed", {false}));
	std::array<AActor*, 1> Actors{Actor};
	ASSERT_TRUE(Editor->AttachActors(*Level, Actors, F.Actor, EAttachmentTransformRule::KeepWorld, {false}));
	const auto Added = Editor->AddComponent(*Actor, DSceneComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Added);
	ASSERT_TRUE(Editor->RenameComponent(*Actor, Added, "GroupedComponent", {false}));
	const auto ComponentCopy = Editor->DuplicateComponent(*Actor, Added, {false});
	ASSERT_TRUE(ComponentCopy);
	ASSERT_TRUE(Editor->ReparentComponent(*Actor, static_cast<DSceneComponent*>(ComponentCopy),
		static_cast<DSceneComponent*>(Added), {false}));
	ASSERT_TRUE(Editor->DeleteComponent(*Actor, ComponentCopy, {false}));
	ASSERT_TRUE(Editor->DetachActors(*Level, Actors, EDetachmentTransformRule::KeepWorld, {false}));
	ASSERT_TRUE(Editor->AttachActors(*Level, Actors, F.Actor, EAttachmentTransformRule::KeepWorld, {false}));
	const auto Duplicated = Editor->DuplicateActors(*Level, Actors, {false});
	ASSERT_FALSE(Duplicated.empty());
	auto* Duplicate = Duplicated.front().Get();
	std::array<AActor*, 1> Duplicates{Duplicate};
	ASSERT_TRUE(Editor->DestroyActors(*Level, Duplicates, {false}));
	ASSERT_TRUE(F.Transactions->End());
	EXPECT_EQ(F.Transactions->GetQueueLength(), 1u);
	EXPECT_EQ(F.Transactions->GetUndoContext(false).Description, "Build actor hierarchy");
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Level->ContainsActor(Actor));
	EXPECT_FALSE(Level->ContainsActor(Duplicate));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Level->ContainsActor(Actor));
	EXPECT_FALSE(Level->ContainsActor(Duplicate));
	EXPECT_EQ(Actor->GetFName(), FName("GroupedRenamed"));
	EXPECT_EQ(Actor->GetAttachParentActor(), F.Actor);
	EXPECT_TRUE(Actor->OwnsComponent(Added));
	EXPECT_EQ(Added->GetFName(), FName("GroupedComponent"));
}

TEST(FActorMutationTests, JoinedActorSpawnsRestoreCleanPackageOnUndo)
{
	FComponentFixture F;
	const auto Directory = Testing::GetTestWorkDirectory() / "GroupedActorMutation";
	std::filesystem::create_directories(Directory);
	Testing::RegisterMountPointForTests("/GroupedActorMutation/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/GroupedActorMutation/Level", Path));
	auto* Package = CreatePackage(Path);
	TStrongObjectPtr<DPackage> PackageRoot(Package);
	auto* Level = F.OpenMap(Package);
	ASSERT_NE(Level, nullptr);
	Package->ClearDirty();
	auto* Editor = F.Editor.GetActorEditor();
	const auto Outer = F.Transactions->Begin("test", "Populate level");
	ASSERT_GE(Outer, 0);
	const auto First = Editor->SpawnActor(*Level, ACameraActor::StaticClass(), "First", {}, {false});
	ASSERT_TRUE(First);
	EXPECT_FALSE(Editor->SpawnActor(*Level, ACameraActor::StaticClass(), "First", {}, {false}, {},
		ESpawnActorNameMode::RequiredReturnNull));
	ASSERT_TRUE(F.Transactions->IsActive());
	ASSERT_TRUE(Editor->SpawnActor(*Level, ACameraActor::StaticClass(), "Second", {}, {false}));
	ASSERT_TRUE(F.Transactions->End());
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(Level->GetActors().empty());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(Level->GetActors().size(), 2u);
}

TEST(FActorMutationTests, BusyHistoryRejectsActorEditingBeforePreparation)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Editor = F.Editor.GetActorEditor();
	auto* Source = F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "BusyProbe");
	ASSERT_NE(Source, nullptr);
	const auto Constructions = FStructuralTestLight::ConstructionCount;
	AActor* Actors[] = {F.Actor};
	const auto Count = Level->GetActors().size();
	EXPECT_TRUE(Editor->PasteActors(*Level, {false}).empty());
	EXPECT_FALSE(Editor->CopyActors(*Level, Actors, {true}));
	ASSERT_TRUE(Editor->CopyActors(*Level, Actors, {false}));
	EXPECT_TRUE(Editor->PasteActors(*Level, {true}).empty());
	FTransBufferTestAccess::SetHistoryBusy(*F.Transactions, true);
	EXPECT_FALSE(Editor->CopyActors(*Level, Actors, {false}));
	EXPECT_TRUE(Editor->PasteActors(*Level, {false}).empty());
	EXPECT_TRUE(Editor->CanEditActor(*F.Actor, {false}));
	EXPECT_FALSE(Editor->CanEditActor(*F.Actor, {true}));
	EXPECT_EQ(Editor->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false}), nullptr);
	EXPECT_EQ(Editor->DuplicateComponent(*F.Actor, Source, {false}), nullptr);
	EXPECT_TRUE(Editor->DuplicateActors(*Level, Actors, {false}).empty());
	EXPECT_EQ(FStructuralTestLight::ConstructionCount, Constructions);
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
	bool bConfigured = false;
	const auto Result = Editor->SpawnActor(*Level, ACameraActor::StaticClass(), "Rejected", {},
		{false}, [&](AActor&) { bConfigured = true; });
	EXPECT_FALSE(Result);
	EXPECT_FALSE(bConfigured);
	EXPECT_EQ(Level->GetActors().size(), Count);
	FTransBufferTestAccess::SetHistoryBusy(*F.Transactions.Get(), false);
	ASSERT_EQ(Editor->DuplicateActors(*Level, Actors, {false}).size(), 1u);
	EXPECT_GT(FStructuralTestLight::ConstructionCount, Constructions);
}

TEST(FComponentMutationTests, AdditionUndoRedoBalancesLifecycleAndSceneMembership)
{
	FComponentFixture F;
	const auto Added = F.Editor.GetActorEditor()->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), F.Actor->GetRootComponent(), {false});
	ASSERT_TRUE(Added);
	auto* Light = static_cast<FStructuralTestLight*>(Added);
	const FObjectKey LightKey(Light);
	EXPECT_EQ(Light->Created, 1u);
	EXPECT_EQ(Light->Registered, 1u);
	EXPECT_EQ(Light->Initialized, 1u);
	EXPECT_TRUE(Light->GetPrimaryComponentTick().IsTickFunctionRegistered());
	ASSERT_TRUE(F.Scene.Lights.contains(Light));
	for (uint32 Repeat = 0; Repeat < 2; ++Repeat)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_TRUE(IsValid(Light));
		EXPECT_FALSE(F.Actor->OwnsComponent(Light));
		EXPECT_FALSE(Light->IsRegistered());
		EXPECT_FALSE(Light->GetPrimaryComponentTick().IsTickFunctionRegistered());
		EXPECT_FALSE(F.Scene.Lights.contains(Light));
		EXPECT_EQ(Light->Destroyed, Repeat + 1);
		EXPECT_EQ(Light->Unregistered, Repeat + 1);
		EXPECT_EQ(Light->Uninitialized, Repeat + 1);
		EXPECT_TRUE(Light->HasAnyObjectFlags(EObjectFlags::Transient));
		CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_EQ(LightKey.ResolveObjectPtr(), Light);
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_TRUE(F.Actor->IsInstanceComponent(Light));
		EXPECT_EQ(Light->Created, Repeat + 2);
		EXPECT_EQ(Light->Registered, Repeat + 2);
		EXPECT_EQ(Light->Initialized, Repeat + 2);
		EXPECT_TRUE(Light->GetPrimaryComponentTick().IsTickFunctionRegistered());
		EXPECT_TRUE(F.Scene.Lights.contains(Light));
		EXPECT_FALSE(Light->HasAnyObjectFlags(EObjectFlags::Transient));
	}
}

TEST(FComponentMutationTests, AdditionPreservesDefaultsAndExplicitChildSnapsBeforeCreation)
{
	FComponentFixture F;
	F.Actor->GetRootComponent()->SetWorldLocation({10.0, 0.0, 0.0});
	const auto Added = F.Editor.GetActorEditor()->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Added);
	auto* Light = static_cast<FStructuralTestLight*>(Added);
	EXPECT_EQ(Light->GetWorldLocation(), FVector3(3.0, 0.0, 0.0));
	EXPECT_EQ(Light->CreatedLocation, Light->GetWorldLocation());
	ASSERT_TRUE(F.Transactions->Undo());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Light->GetWorldLocation(), FVector3(3.0, 0.0, 0.0));
	const auto Child = F.Editor.GetActorEditor()->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), Light, {false});
	ASSERT_TRUE(Child);
	EXPECT_EQ(static_cast<DSceneComponent*>(Child)->GetRelativeLocation(), FVector3(0.0));
	EXPECT_EQ(static_cast<FStructuralTestLight*>(Child)->CreatedLocation, Light->GetWorldLocation());
}

TEST(FComponentMutationTests, DeletionPreservesIdentityForEarlierPropertyHistoryAndChildren)
{
	FComponentFixture F;
	auto* Light = static_cast<FStructuralTestLight*>(F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Light"));
	ASSERT_TRUE(Light->SetComponentTickGroup(ETickingGroup::PostPhysics));
	Light->SetComponentTickEnabled(true);
	Light->SetRelativeLocation({4.0, 0.0, 0.0});
	auto* Child = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	Child->SetRelativeLocation({2.0, 0.0, 0.0});
	ASSERT_TRUE(Child->AttachToComponent(Light, EAttachmentTransformRule::KeepRelative));
	const auto Instances = F.Actor->GetInstanceComponents();
	{
		Durin::FScopedTransaction Transaction("test", "Edit light before deletion", nullptr);
		(void)Light->Modify();
		Light->SetRelativeLocation({9.0, 0.0, 0.0});
	}
	const auto Before = Child->GetWorldLocation();
	ASSERT_TRUE(F.Editor.GetActorEditor()->DeleteComponent(*F.Actor, Light, {false}));
	EXPECT_FALSE(Light->IsRegistered());
	EXPECT_FALSE(Light->GetPrimaryComponentTick().IsTickFunctionRegistered());
	EXPECT_TRUE(Light->IsComponentTickEnabled());
	EXPECT_EQ(Light->GetPrimaryComponentTick().GetTickGroup(), ETickingGroup::PostPhysics);
	EXPECT_EQ(Child->GetAttachParent(), nullptr);
	EXPECT_EQ(Child->GetWorldLocation(), Before);
	EXPECT_FALSE(F.Scene.Lights.contains(Light));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(F.Actor->GetInstanceComponents(), Instances);
	EXPECT_TRUE(Light->GetPrimaryComponentTick().IsTickFunctionRegistered());
	EXPECT_TRUE(Light->IsComponentTickEnabled());
	EXPECT_EQ(Light->GetPrimaryComponentTick().GetTickGroup(), ETickingGroup::PostPhysics);
	EXPECT_EQ(Child->GetAttachParent(), Light);
	EXPECT_EQ(Child->GetWorldLocation(), Before);
	ASSERT_TRUE(F.Scene.Lights.contains(Light));
	EXPECT_EQ(F.Scene.Lights.at(Light), Light->GetWorldLocation());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Light->GetRelativeLocation(), FVector3(4.0, 0.0, 0.0));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Light->GetRelativeLocation(), FVector3(9.0, 0.0, 0.0));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_FALSE(F.Scene.Lights.contains(Light));
	EXPECT_FALSE(F.Actor->OwnsComponent(Light));
	EXPECT_FALSE(Light->GetPrimaryComponentTick().IsTickFunctionRegistered());
	EXPECT_TRUE(Light->IsComponentTickEnabled());
	EXPECT_EQ(Light->GetPrimaryComponentTick().GetTickGroup(), ETickingGroup::PostPhysics);
}

TEST(FComponentMutationTests, DuplicationRebuildsSplineCacheAndPreservesDetachedTransform)
{
	FComponentFixture F;
	F.Actor->GetRootComponent()->SetWorldLocation({10.0, 0.0, 0.0});
	auto* Source = static_cast<DSplineComponent*>(F.Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Spline"));
	FSplinePoint Start, End;
	End.Position = {100.0, 0.0, 0.0};
	Source->SetSplinePoints({Start, End});
	ASSERT_TRUE(Source->DetachFromComponent());
	Source->SetWorldLocation({7.0, 0.0, 0.0});
	NewObject<DObject>(Source, "Payload");
	const auto Result = F.Editor.GetActorEditor()->DuplicateComponent(*F.Actor, Source, {false});
	ASSERT_TRUE(Result);
	auto* Copy = static_cast<DSplineComponent*>(Result);
	EXPECT_NE(Copy, Source);
	EXPECT_NE(Copy->GetFName(), Source->GetFName());
	const auto Inners = GDObjectArray.GetObjectsWithOuter(Copy, EObjectQueryScope::LiveOnly);
	EXPECT_TRUE(Inners.empty());
	EXPECT_EQ(Copy->GetAttachParent(), nullptr);
	EXPECT_EQ(Copy->GetWorldLocation(), Source->GetWorldLocation());
	EXPECT_NEAR(Copy->GetLocalSplineLength(), Source->GetLocalSplineLength(), 1.e-6);
	ASSERT_TRUE(F.Transactions->Undo());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Copy->GetAttachParent(), nullptr);
	EXPECT_EQ(Copy->GetWorldLocation(), Source->GetWorldLocation());
	EXPECT_NEAR(Copy->GetLocalSplineLength(), 100.0, 1.e-6);
}

TEST(FComponentMutationTests, DuplicatePublishesCopiedFieldsBeforeFirstLifecycleAndRegister)
{
	FComponentFixture F;
	auto* Source = static_cast<FStructuralTestLight*>(F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Source"));
	Source->SetRelativeLocation({8.0, 0.0, 0.0});
	const auto Result = F.Editor.GetActorEditor()->DuplicateComponent(*F.Actor, Source, {false});
	ASSERT_TRUE(Result);
	auto* Copy = static_cast<FStructuralTestLight*>(Result);
	EXPECT_EQ(Copy->Created, 1u);
	EXPECT_EQ(Copy->Registered, 1u);
	EXPECT_EQ(Copy->CreatedLocation, Source->GetWorldLocation());
	EXPECT_EQ(Copy->GetAttachParent(), Source->GetAttachParent());
	EXPECT_EQ(F.Scene.Lights.at(Copy), Source->GetWorldLocation());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(F.Scene.Lights.contains(Copy));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(F.Scene.Lights.at(Copy), Source->GetWorldLocation());
}

TEST(FComponentMutationTests, UndoRootDeletionRegistersRestoredComponent)
{
	FComponentFixture F;
	auto* Empty = F.World->SpawnActor<AActor>("Empty");
	const auto Result = F.Editor.GetActorEditor()->AddComponent(*Empty, DSceneComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Result);
	EXPECT_EQ(Empty->GetRootComponent(), Result);
	Result->UnregisterComponent();
	ASSERT_TRUE(F.Editor.GetActorEditor()->DeleteComponent(*Empty, Result, {false}));
	EXPECT_EQ(Empty->GetRootComponent(), nullptr);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Empty->GetRootComponent(), Result);
	EXPECT_TRUE(Result->IsRegistered());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Empty->GetRootComponent(), nullptr);
}

TEST(FComponentMutationTests, RejectionDoesNotPublishAndDiscardedInactiveComponentsAreCollected)
{
	FComponentFixture F;
	const auto Count = F.Actor->GetComponents().size();
	FTransBufferTestAccess::SetHistoryBusy(*F.Transactions.Get(), true);
	ASSERT_FALSE(F.Editor.GetActorEditor()->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false}));
	EXPECT_EQ(F.Actor->GetComponents().size(), Count);
	FTransBufferTestAccess::SetHistoryBusy(*F.Transactions.Get(), false);
	ASSERT_FALSE(F.Editor.GetActorEditor()->DeleteComponent(*F.Actor, F.Actor->GetRootComponent(), {false}));
	ASSERT_FALSE(F.Editor.GetActorEditor()->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {true}));
	const auto Added = F.Editor.GetActorEditor()->AddComponent(*F.Actor, DStaticMeshComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Added);
	EXPECT_TRUE(F.Scene.Primitives.contains(static_cast<DPrimitiveComponent*>(Added)));
	TWeakObjectPtr<DActorComponent> Weak(Added);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(F.Scene.Primitives.contains(static_cast<DPrimitiveComponent*>(Added)));
	F.Transactions->Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Weak.Get(), nullptr);
}

TEST(FComponentMutationTests, RootUndoRestoresRecordedInstanceMembership)
{
	FComponentFixture F;
	auto* Owner = F.World->SpawnActor<AActor>("RootOwner");
	const auto Added = F.Editor.GetActorEditor()->AddComponent(*Owner, DSceneComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Added);
	ASSERT_TRUE(F.Editor.GetActorEditor()->DeleteComponent(*Owner, Added, {false}));
	auto* Replacement = static_cast<DSceneComponent*>(Owner->AddInstanceComponent(DSceneComponent::StaticClass(), "Replacement"));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Owner->GetRootComponent(), Added);
	EXPECT_TRUE(Owner->OwnsComponent(Added));
	EXPECT_FALSE(Owner->OwnsComponent(Replacement));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_FALSE(Owner->OwnsComponent(Added));
}

TEST(FComponentMutationTests, RenamePreservesIdentityAndEarlierPropertyHistory)
{
	FComponentFixture F;
	auto* Light = static_cast<FStructuralTestLight*>(F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Light"));
	const FName Before = Light->GetFName();
	const auto Path = Light->GetObjectPath();
	{
		Durin::FScopedTransaction Transaction("test", "Edit before rename", nullptr);
		(void)Light->Modify();
		Light->SetRelativeLocation({9.0, 0.0, 0.0});
	}
	const auto Instances = F.Actor->GetInstanceComponents();
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Light, "Renamed", {false}));
	EXPECT_EQ(Light->GetFName(), FName("Renamed"));
	EXPECT_NE(Light->GetObjectPath(), Path);
	const auto Head = F.Transactions->GetUndoContext().TransactionId;
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Light, "Renamed", {false}));
	EXPECT_EQ(F.Transactions->GetUndoContext().TransactionId, Head);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Light->GetFName(), Before);
	EXPECT_EQ(Light->GetObjectPath(), Path);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Light->GetRelativeLocation(), FVector3(3.0, 0.0, 0.0));
	ASSERT_TRUE(F.Transactions->Redo());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Light->GetFName(), FName("Renamed"));
	EXPECT_EQ(F.Actor->GetInstanceComponents(), Instances);
	EXPECT_EQ(Light->Registered, 1u);
	EXPECT_EQ(Light->Created, 1u);
	EXPECT_TRUE(F.Scene.Lights.contains(Light));
}

TEST(FComponentMutationTests, RenameNativeRootRestoresNameWithoutChangingRootOrRenderMembership)
{
	FComponentFixture F;
	auto* Root = F.Actor->GetRootComponent();
	const auto Before = Root->GetFName();
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Root, "RenamedRoot", {false}));
	EXPECT_EQ(Root->GetFName(), FName("RenamedRoot"));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Root->GetFName(), Before);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Root->GetFName(), FName("RenamedRoot"));
	EXPECT_EQ(F.Actor->GetRootComponent(), Root);
	EXPECT_TRUE(Root->IsRegistered());
	EXPECT_TRUE(F.Scene.Primitives.contains(static_cast<DPrimitiveComponent*>(Root)));
}

TEST(FComponentMutationTests, RenameReservesInactiveNamesAndUndoDisplacesLiveConflicts)
{
	FComponentFixture F;
	const auto Inactive = F.Editor.GetActorEditor()->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Inactive);
	const auto Reserved = Inactive->GetFName();
	ASSERT_TRUE(F.Transactions->Undo());
	auto* Component = F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Original");
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Component, Reserved, {false}));
	EXPECT_NE(Component->GetFName(), Reserved);
	const auto After = Component->GetFName();
	auto* Conflict = F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Original");
	const auto Head = F.Transactions->GetUndoContext().TransactionId;
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_NE(Conflict->GetFName(), FName("Original"));
	EXPECT_EQ(Conflict->GetOuter(), F.Actor);
	EXPECT_EQ(Component->GetFName(), FName("Original"));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Component->GetFName(), After);
}

TEST(FComponentMutationTests, ReparentRestoresBothSidesDescendantsAndRenderTransforms)
{
	FComponentFixture F;
	auto* Root = F.Actor->GetRootComponent();
	Root->SetWorldLocation({10.0, 0.0, 0.0});
	auto* Parent = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
	ASSERT_TRUE(Parent->DetachFromComponent());
	Parent->SetWorldLocation({30.0, 0.0, 0.0});
	auto* Light = static_cast<FStructuralTestLight*>(F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Light"));
	Light->SetRelativeLocation({4.0, 0.0, 0.0});
	auto* Child = static_cast<FStructuralTestLight*>(F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Child"));
	ASSERT_TRUE(Child->AttachToComponent(Light, EAttachmentTransformRule::KeepRelative));
	Child->SetRelativeLocation({2.0, 0.0, 0.0});
	const auto Instances = F.Actor->GetInstanceComponents();
	ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Light, Parent, {false}));
	int AttachmentRestores = 0;
	Light->BeforeAttachmentRestore = [&] {
		++AttachmentRestores;
		auto* RestoredParent = Light->GetAttachParent();
		ASSERT_NE(RestoredParent, nullptr);
		EXPECT_FALSE(std::ranges::contains(RestoredParent->GetAttachChildren(), TObjectPtr<DSceneComponent>(Light)));
	};
	EXPECT_EQ(Light->GetWorldLocation(), FVector3(14.0, 0.0, 0.0));
	EXPECT_EQ(Light->GetRelativeLocation(), FVector3(-16.0, 0.0, 0.0));
	for (int Repeat = 0; Repeat < 2; ++Repeat)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_EQ(Light->GetAttachParent(), Root);
		EXPECT_FALSE(std::ranges::contains(Parent->GetAttachChildren(), Light, [](const auto& Entry) { return Entry.Get(); }));
		EXPECT_TRUE(std::ranges::contains(Root->GetAttachChildren(), Light, [](const auto& Entry) { return Entry.Get(); }));
		Root->SetWorldLocation({15.0, 0.0, 0.0});
		EXPECT_EQ(Light->GetWorldLocation(), FVector3(19.0, 0.0, 0.0));
		EXPECT_EQ(Child->GetWorldLocation(), FVector3(21.0, 0.0, 0.0));
		EXPECT_EQ(F.Scene.Lights.at(Child), Child->GetWorldLocation());
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_EQ(Light->GetAttachParent(), Parent);
		EXPECT_EQ(Light->GetRelativeLocation(), FVector3(-16.0, 0.0, 0.0));
		EXPECT_FALSE(std::ranges::contains(Root->GetAttachChildren(), Light, [](const auto& Entry) { return Entry.Get(); }));
		Parent->SetWorldLocation({40.0, 0.0, 0.0});
		EXPECT_EQ(Light->GetWorldLocation(), FVector3(24.0, 0.0, 0.0));
		EXPECT_EQ(Child->GetWorldLocation(), FVector3(26.0, 0.0, 0.0));
		EXPECT_EQ(F.Scene.Lights.at(Light), Light->GetWorldLocation());
		EXPECT_EQ(F.Scene.Lights.at(Child), Child->GetWorldLocation());
		Parent->SetWorldLocation({30.0, 0.0, 0.0});
		Root->SetWorldLocation({10.0, 0.0, 0.0});
	}
	EXPECT_EQ(F.Actor->GetInstanceComponents(), Instances);
	EXPECT_EQ(AttachmentRestores, 4);
	Light->BeforeAttachmentRestore = {};
	EXPECT_EQ(Light->Created, 1u);
	EXPECT_EQ(Light->Registered, 1u);
}

TEST(FComponentMutationTests, ReparentSupportsDetachedStateAndRejectsInvalidEdits)
{
	FComponentFixture F;
	auto* Component = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Moving"));
	auto* Child = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	ASSERT_TRUE(Child->AttachToComponent(Component, EAttachmentTransformRule::KeepRelative));
	auto* Foreign = F.World->SpawnActor<AStaticMeshActor>("Foreign");
	const auto Before = Component->GetWorldLocation();
	EXPECT_FALSE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Component, Child, {false}));
	EXPECT_FALSE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Component, Foreign->GetRootComponent(), {false}));
	EXPECT_FALSE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, F.Actor->GetRootComponent(), Component, {false}));
	EXPECT_FALSE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Component, nullptr, {true}));
	EXPECT_FALSE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Component, "New", {true}));
	EXPECT_FALSE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Foreign->GetRootComponent(), "New", {false}));
	EXPECT_FALSE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Component, FName(), {false}));
	EXPECT_FALSE(F.Transactions->CanUndo());
	ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Component, nullptr, {false}));
	EXPECT_EQ(Component->GetAttachParent(), nullptr);
	EXPECT_EQ(Component->GetWorldLocation(), Before);
	const auto Head = F.Transactions->GetUndoContext().TransactionId;
	ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Component, nullptr, {false}));
	EXPECT_EQ(F.Transactions->GetUndoContext().TransactionId, Head);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Component->GetAttachParent(), F.Actor->GetRootComponent());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(Component->GetAttachParent(), nullptr);
}

TEST(FComponentMutationTests, ReparentRestoresSnapshotAndCompletesRedoWhenParentWouldCycle)
{
	FComponentFixture F;
	auto* Moving = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Moving"));
	auto* Parent = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
	ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Moving, Parent, {false}));
	ASSERT_TRUE(Moving->DetachFromComponent());
	ASSERT_TRUE(F.Transactions->Undo());
	ASSERT_EQ(Moving->GetAttachParent(), F.Actor->GetRootComponent());
	// Undo captured the external detached state as its inverse.
	ASSERT_TRUE(F.Transactions->Redo());
	ASSERT_EQ(Moving->GetAttachParent(), nullptr);
	ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Moving, Parent, {false}));
	ASSERT_TRUE(F.Transactions->Undo());
	ASSERT_TRUE(Parent->AttachToComponent(Moving, EAttachmentTransformRule::KeepWorld));
	const auto Redo = F.Transactions->GetRedoContext().TransactionId;
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(F.Transactions->GetUndoContext().TransactionId, Redo);
	EXPECT_EQ(Moving->GetAttachParent(), nullptr);
	EXPECT_EQ(Parent->GetAttachParent(), Moving);
}

TEST(FComponentMutationTests, AllComponentStructureCommandsShareOneHistoryAcrossCollection)
{
	FComponentFixture F;
	const auto Added = F.Editor.GetActorEditor()->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false});
	const auto Parent = F.Editor.GetActorEditor()->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Added);
	ASSERT_TRUE(Parent);
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Added, "Renamed", {false}));
	ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, static_cast<DSceneComponent*>(Added), static_cast<DSceneComponent*>(Parent), {false}));
	const auto Copy = F.Editor.GetActorEditor()->DuplicateComponent(*F.Actor, Added, {false});
	ASSERT_TRUE(Copy);
	ASSERT_TRUE(F.Editor.GetActorEditor()->DeleteComponent(*F.Actor, Added, {false}));
	for (int Step = 0; Step < 6; ++Step) { ASSERT_TRUE(F.Transactions->Undo()) << Step; CollectGarbage(Durin::EObjectFlags::Standalone); }
	EXPECT_FALSE(F.Actor->OwnsComponent(Added));
	EXPECT_FALSE(F.Actor->OwnsComponent(Copy));
	EXPECT_FALSE(F.Actor->OwnsComponent(Parent));
	for (int Step = 0; Step < 6; ++Step) { ASSERT_TRUE(F.Transactions->Redo()); CollectGarbage(Durin::EObjectFlags::Standalone); }
	EXPECT_FALSE(F.Actor->OwnsComponent(Added));
	EXPECT_TRUE(F.Actor->OwnsComponent(Copy));
	EXPECT_EQ(static_cast<DSceneComponent*>(Copy)->GetAttachParent(), Parent);
	EXPECT_TRUE(F.Scene.Lights.contains(static_cast<DLightComponent*>(Copy)));
}

TEST(FActorMutationTests, NameAndLabelEditsMarkDirtyBeforeTransactionCommit)
{
	FComponentFixture F;
	const auto Directory = Testing::CreateTestFixtureDirectory("NameEditDirty");
	Testing::RegisterMountPointForTests("/NameEditDirty/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/NameEditDirty/Level", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	ASSERT_TRUE(Package);
	auto* Level = F.OpenMap(Package.Get());
	ASSERT_NE(Level, nullptr);
	auto* Actor = Level->SpawnActor<AActor>("Original");
	ASSERT_TRUE(Actor);
	auto* Child = Actor->AddInstanceComponent(DActorComponent::StaticClass(), "Child");
	ASSERT_TRUE(Child);
	auto* Editor = F.Editor.GetActorEditor();
	FScopedTransaction Scope("Name and label edits");
	Package->ClearDirty();
	ASSERT_TRUE(Editor->SetActorLabel(*Level, Actor, "Display", {false}));
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	ASSERT_TRUE(Editor->RenameActor(*Level, Actor, "Internal", {false}));
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	ASSERT_TRUE(Editor->RenameComponent(*Actor, Child, "RenamedChild", {false}));
	EXPECT_TRUE(Package->IsDirty());
}

TEST(FComponentMutationTests, DirtyNotificationCancellationAllowsLabelRenameAndReparentWithoutUndoHistory)
{
	FComponentFixture F;
	const auto Directory = Testing::CreateTestFixtureDirectory("CancelOnDirty");
	Testing::RegisterMountPointForTests("/CancelOnDirty/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CancelOnDirty/Level", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	auto* Level = F.OpenMap(Package.Get());
	ASSERT_NE(Level, nullptr);
	auto* Actor = Level->SpawnActor<AStaticMeshActor>("Original");
	ASSERT_TRUE(Actor);
	auto* Child = static_cast<DSceneComponent*>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	auto* Parent = static_cast<DSceneComponent*>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
	ASSERT_TRUE(Child && Parent);
	ASSERT_NE(Child->GetAttachParent(), Parent);
	auto* Editor = F.Editor.GetActorEditor();
	int Cancellations = 0;
	const auto Handle = OnAssetPackagesChanged().AddLambda([&](const Durin::FPackagePath*) {
		if (F.Transactions->IsActive())
		{
			++Cancellations;
			F.Transactions->Cancel();
		}
	});
	EXPECT_TRUE(Editor->SetActorLabel(*Level, Actor, "New label", {false}));
	EXPECT_EQ(Cancellations, 1);
	EXPECT_EQ(Actor->GetActorLabel(), "New label");
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
	EXPECT_TRUE(Editor->RenameActor(*Level, Actor, "NewName", {false}));
	EXPECT_TRUE(Editor->RenameComponent(*Actor, Child, "NewChild", {false}));
	EXPECT_TRUE(Editor->ReparentComponent(*Actor, Child, Parent, {false}));
	OnAssetPackagesChanged().Remove(Handle);
	EXPECT_EQ(Cancellations, 4);
	EXPECT_EQ(Actor->GetFName(), FName("NewName"));
	EXPECT_EQ(Child->GetFName(), FName("NewChild"));
	EXPECT_EQ(Child->GetAttachParent(), Parent);
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
}

TEST(FComponentMutationTests, RemovalCallbacksCanDirtyOtherPackagesOnlyOutsideBufferReplay)
{
	FComponentFixture F;
	const auto Directory = Testing::CreateTestFixtureDirectory("CallbackDirty");
	Testing::RegisterMountPointForTests("/CallbackDirty/", Directory.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CallbackDirty/Witness", Path));
	TStrongObjectPtr<DPackage> Other(CreatePackage(Path));
	auto* Witness = NewObject<DLevel>(Other.Get(), "Witness");
	auto* Light = F.Actor->AddInstanceComponent(FStructuralTestLight::StaticClass(), "Light");
	ASSERT_NE(Light, nullptr);
	struct FResetProbes
	{
		~FResetProbes() { FStructuralTestLight::UnregisterProbe = {}; FStructuralTestLight::RegisterProbe = {}; }
	} Reset;
	int Calls = 0;
	auto MarkWitness = [&](FStructuralTestLight&) { ++Calls; Witness->MarkPackageDirty(); };
	FStructuralTestLight::UnregisterProbe = MarkWitness;
	FStructuralTestLight::RegisterProbe = MarkWitness;
	Other->ClearDirty();
	ASSERT_TRUE(F.Editor.GetActorEditor()->DeleteComponent(*F.Actor, Light, {false}));
	EXPECT_TRUE(Other->IsDirty());
	Other->ClearDirty();
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Other->IsDirty());
	int Completions = 0;
	const auto Completion = F.Transactions->OnRedo().AddLambda([&](const auto&, bool) { ++Completions; Witness->MarkPackageDirty(); });
	EXPECT_TRUE(F.Transactions->Redo());
	EXPECT_FALSE(Other->IsDirty());
	EXPECT_EQ(Calls, 3);

	EXPECT_FALSE(F.Transactions->Redo());
	F.Transactions->OnRedo().Remove(Completion);
	EXPECT_EQ(Completions, 2);
	EXPECT_TRUE(Other->IsDirty());
}

TEST(FComponentMutationTests, StructuralEditsRestorePackageContentsAndDirtyState)
{
	FComponentFixture F;
	static uint32 NextPackage = 1;
	static const bool bMounted = [] {
		const auto Directory = Testing::GetTestWorkDirectory() / "ComponentMutation";
		std::filesystem::create_directories(Directory);
		Testing::RegisterMountPointForTests("/ComponentMutation/", Directory.generic_string() + "/");
		return true;
	}();
	(void)bMounted;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(std::format("/ComponentMutation/Level_{}", NextPackage++), Path));
	auto* Package = CreatePackage(Path);
	TStrongObjectPtr<DPackage> PackageRoot(Package);
	auto* Level = F.OpenMap(Package);
	ASSERT_NE(Level, nullptr);
	auto* Owner = Level->SpawnActor<AActor>("Owner");
	Package->ClearDirty();
	const auto Mode = EPackageSaveMode::Complete;
	ObjectPackage::FLinkerTables Baseline, Active, Absent;
	ASSERT_TRUE(CapturePackage(Package, Baseline, Mode));
	const auto Added = F.Editor.GetActorEditor()->AddComponent(*Owner, DSceneComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Added);
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(CapturePackage(Package, Active, Mode));
	EXPECT_EQ(Active.Exports.size(), Baseline.Exports.size() + 1);
	ASSERT_TRUE(F.Editor.GetActorEditor()->DeleteComponent(*Owner, Added, {false}));
	ASSERT_TRUE(CapturePackage(Package, Absent, Mode));
	EXPECT_EQ(Absent.Exports.size(), Baseline.Exports.size());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Package->IsDirty());
	Absent = {};
	ASSERT_TRUE(CapturePackage(Package, Absent, Mode));
	EXPECT_EQ(Absent.Exports.size(), Baseline.Exports.size());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Package->IsDirty());
	auto* Parent = static_cast<DSceneComponent*>(Owner->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
	auto* Child = static_cast<DSceneComponent*>(Owner->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
	Package->ClearDirty();
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*Owner, Child, "Renamed", {false}));
	ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*Owner, Child, Parent, {false}));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(F.Transactions->Redo());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(Child->GetAttachParent(), Parent);
	EXPECT_EQ(Child->GetFName(), FName("Renamed"));
	auto* Actor = Level->SpawnActor<AStaticMeshActor>("ActorHistory");
	Package->ClearDirty();
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*Owner, Child, "SecondName", {false}));
	ASSERT_TRUE(F.Editor.GetActorEditor()->RenameActor(*Level, Actor, "RenamedActor", {false}));
	AActor* Target = Actor;
	const auto Copy = F.Editor.GetActorEditor()->DuplicateActors(*Level, {&Target, 1}, {false});
	ASSERT_FALSE(Copy.empty());
	ASSERT_TRUE(F.Editor.GetActorEditor()->DestroyActors(*Level, {&Target, 1}, {false}));
	EXPECT_TRUE(Actor->HasAnyObjectFlags(EObjectFlags::Transient));
	ObjectPackage::FLinkerTables ActorCapture;
	ASSERT_TRUE(CapturePackage(Package, ActorCapture, Mode));
	for (int Step = 0; Step < 4; ++Step) ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Level->FindActorByName("ActorHistory"), Actor);
	for (int Step = 0; Step < 4; ++Step) ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Package->IsDirty());
	F.Transactions->Reset();
	MarkObjectHierarchyAsGarbage(Package);
}

TEST(FActorMutationTests, SpawnConfiguresOnceAndRejectsPublicationWhenTransactionStartMakesLevelReadOnly)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	FActorEditContext Context{false};
	const auto Listener = F.Transactions->OnTransactionStateChanged().AddLambda(
		[&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event == ETransactionStateEventType::TransactionStarted) Context.bReadOnly = true;
		});
	int ConfigureCalls = 0;
	std::string Reason;
	auto* Spawned = F.Editor.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), "ReadOnlyAtStart", {}, Context,
		[&](AActor& Actor) {
			++ConfigureCalls;
			EXPECT_TRUE(Context.bReadOnly);
			EXPECT_FALSE(Level->ContainsActor(&Actor));
		}, ESpawnActorNameMode::Requested, {}, &Reason);
	F.Transactions->OnTransactionStateChanged().Remove(Listener);
	EXPECT_EQ(ConfigureCalls, 1);
	EXPECT_EQ(Spawned, nullptr);
	EXPECT_EQ(Reason, "The level is read-only.");
	EXPECT_EQ(Level->FindActorByName("ReadOnlyAtStart"), nullptr);
	EXPECT_FALSE(F.Transactions->IsActive());
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
}

TEST(FActorMutationTests, FailedSpawnPreservesUndoForConfigurationEditToExistingActor)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	F.Actor->SetFlags(EObjectFlags::Transactional);
	const auto OriginalLabel = F.Actor->GetActorLabel();
	FActorEditContext Context{false};
	auto* Spawned = F.Editor.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), "Unpublished", {}, Context,
		[&](AActor&) {
			EXPECT_TRUE(F.Actor->SetActorLabel("Edited during spawn"));
			Context.bReadOnly = true;
		});
	ASSERT_EQ(Spawned, nullptr);
	EXPECT_EQ(Level->FindActorByName("Unpublished"), nullptr);
	EXPECT_EQ(F.Actor->GetActorLabel(), "Edited during spawn");
	ASSERT_EQ(F.Transactions->GetQueueLength(), 1u);
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(F.Actor->GetActorLabel(), OriginalLabel);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(F.Actor->GetActorLabel(), "Edited during spawn");
	EXPECT_EQ(Level->FindActorByName("Unpublished"), nullptr);
}

TEST(FActorMutationTests, RenameUsesEntryPermissionWhenTransactionStartedChangesContext)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Level = F.World->GetCurrentLevel();
	FActorEditContext Context{false};
	const auto Listener = F.Transactions->OnTransactionStateChanged().AddLambda(
		[&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event == ETransactionStateEventType::TransactionStarted) Context.bReadOnly = true;
		});
	const bool bRenamed = Editor->RenameActor(*Level, F.Actor, "Renamed", Context);
	F.Transactions->OnTransactionStateChanged().Remove(Listener);
	ASSERT_TRUE(Context.bReadOnly);
	ASSERT_TRUE(bRenamed);
	EXPECT_EQ(F.Actor->GetFName(), FName("Renamed"));
	EXPECT_FALSE(Editor->RenameActor(*Level, F.Actor, "ReadOnly", Context));
}

TEST(FActorMutationTests, SpawnRejectsClosedTargetWorldAfterConfiguration)
{
	FComponentFixture F;
	TStrongObjectPtr<DLevel> Original(F.World->GetCurrentLevel());
	AActor* Prepared = nullptr;
	bool bObservedRetirement = false;
	FObjectReferencePurgeRegistration Observer([&](DObject& Object) {
		if (&Object == Prepared)
		{
			bObservedRetirement = true;
			EXPECT_EQ(Object.GetOuter(), GetTransientPackage());
		}
	});
	std::string Reason;
	auto* Spawned = F.Editor.GetActorEditor()->SpawnActor(*Original, AActor::StaticClass(), "Unpublished", {}, {false},
		[&](AActor& Actor) {
			Prepared = &Actor;
			F.World->CleanupWorld();
		}, ESpawnActorNameMode::Requested, {}, &Reason);
	ASSERT_NE(Prepared, nullptr);
	EXPECT_FALSE(IsValid(Prepared));
	EXPECT_EQ(Spawned, nullptr);
	EXPECT_TRUE(bObservedRetirement);
	EXPECT_EQ(Prepared->GetOuter(), GetTransientPackage());
	EXPECT_EQ(Reason, "The target is not the current editor level.");
	EXPECT_EQ(Original->FindActorByName("Unpublished"), nullptr);
	EXPECT_EQ(F.Transactions->GetQueueLength(), 0u);
}

TEST(FActorMutationTests, PreparationRejectsRecursionAndCleansRejectedObjects)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Editor = F.Editor.GetActorEditor();
	AActor* Prepared = nullptr;
	std::string Reason;
	FActorEditContext Context{false};
	const auto Rejected = Editor->SpawnActor(*Level, AActor::StaticClass(), "Unpublished", {}, Context, [&](AActor& Actor) {
		Prepared = &Actor;
		EXPECT_TRUE(F.Transactions->IsActive());
		const auto Recursive = Editor->SpawnActor(*Level, AActor::StaticClass(), "Recursive", {}, {false});
		EXPECT_FALSE(Recursive);
		EXPECT_FALSE(Editor->RenameActor(*Level, F.Actor, "NestedRename", {false}));
		EXPECT_FALSE(Editor->CanEditActor(*F.Actor, {false}));
		Context.bReadOnly = true;
	}, ESpawnActorNameMode::Requested, {}, &Reason);
	EXPECT_FALSE(Rejected);
	EXPECT_EQ(Reason, "The level is read-only.");
	EXPECT_FALSE(IsValid(Prepared));
	EXPECT_FALSE(F.Transactions->IsActive());
	EXPECT_FALSE(F.Transactions->CanUndo());
	const auto Succeeded = Editor->SpawnActor(*Level, AActor::StaticClass(), "Unpublished", {}, {false});
	ASSERT_TRUE(Succeeded);
	EXPECT_EQ(Succeeded->GetFName(), FName("Unpublished"));
}

TEST(FActorMutationTests, DetachedOwnerAndDuplicateAttachmentParticipantsAreRejectedBeforeWrites)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Editor = F.Editor.GetActorEditor();
	AActor* Targets[] = {F.Actor, F.Actor};
	EXPECT_FALSE(Editor->AttachActors(*Level, Targets, F.Actor, EAttachmentTransformRule::KeepWorld, {false}));
	AActor* Actor = F.Actor;
	ASSERT_TRUE(Editor->DestroyActors(*Level, {&Actor, 1}, {false}));
	EXPECT_FALSE(Editor->AddComponent(*Actor, DSceneComponent::StaticClass(), nullptr, {false}));
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(Level->ContainsActor(Actor));
}

TEST(FActorMutationTests, WrongThreadCannotEnterActorOrComponentPreparation)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Editor = F.Editor.GetActorEditor();
	AActor* WorkerResult = nullptr;
	DActorComponent* WorkerComponentResult = nullptr;
	auto* Service = Editor;
	std::thread Worker([&] {
		WorkerResult = Service->SpawnActor(*Level, AActor::StaticClass(), "Worker", {}, {false});
		WorkerComponentResult = Service->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false});
	});
	Worker.join();
	EXPECT_FALSE(WorkerResult);
	EXPECT_FALSE(WorkerComponentResult);
	EXPECT_EQ(Level->FindActorByName("Worker"), nullptr);
	EXPECT_FALSE(F.Transactions->CanUndo());
}

TEST(FActorMutationTests, RuntimeDuplicationStopsWhenAComponentRetiresItsRoot)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Parent = Level->SpawnActor<AStaticMeshActor>("SourceParent");
	ASSERT_TRUE(Parent->AddInstanceComponent(FStructuralTestLight::StaticClass(), "RetireCopy"));
	ASSERT_TRUE(Parent->AddInstanceComponent(FStructuralTestLight::StaticClass(), "SkippedAfterRetirement"));
	struct FResetProbe { ~FResetProbe() { FStructuralTestLight::PostLoadProbe = {}; } } Reset;
	int Calls = 0;
	FStructuralTestLight::PostLoadProbe = [&](FStructuralTestLight& Component) {
		auto* Copy = Cast<AActor>(Component.GetOuter());
		++Calls;
		if (Copy && Copy != Parent) MarkObjectHierarchyAsGarbage(Copy);
	};
	const auto Immediate = DuplicateObject(Parent, Level, "RetiredDuringPostLoad");
	ASSERT_FALSE(Immediate);
	EXPECT_EQ(Immediate.error().Code, EObjectGraphError::InvalidRoot);
	ASSERT_EQ(Calls, 1);
}

TEST(FActorMutationTests, UnavailableServiceAndBusyHistoryRejectBeforePreparation)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	TStrongObjectPtr<DEditorActorSubsystem> Unavailable(NewObject<DEditorActorSubsystem>());
	EXPECT_FALSE(Unavailable->SpawnActor(*Level, AActor::StaticClass(), "Unavailable", {}, {false}));
	FTransBufferTestAccess::SetHistoryBusy(*F.Transactions, true);
	auto* Editor = F.Editor.GetActorEditor();
	EXPECT_FALSE(Editor->SpawnActor(*Level, AActor::StaticClass(), "FinalizationBlocked", {}, {false}));
	EXPECT_EQ(Level->FindActorByName("FinalizationBlocked"), nullptr);
}

TEST(FComponentMutationTests, DetachedOwnerRestoresComponentOwnershipWithoutActivation)
{
	for (int Operation = 0; Operation < 4; ++Operation)
	{
		SCOPED_TRACE(Operation);
		FComponentFixture F;
		auto* Level = F.World->GetCurrentLevel();
		auto* Child = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Child"));
		auto* Parent = static_cast<DSceneComponent*>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
		auto* Editor = F.Editor.GetActorEditor();
		bool Result = false;
		switch (Operation)
		{
		case 0: Result = Editor->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false}); break;
		case 1: Result = Editor->DeleteComponent(*F.Actor, Child, {false}); break;
		case 2: Result = Editor->RenameComponent(*F.Actor, Child, "Renamed", {false}); break;
		case 3: Result = Editor->ReparentComponent(*F.Actor, Child, Parent, {false}); break;
		}
		ASSERT_TRUE(Result);
		const auto Name = Child->GetFName();
		const auto Count = F.Actor->GetComponents().size();
		ASSERT_TRUE(Level->RemoveActor(F.Actor));
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_EQ(Child->GetFName(), FName("Child"));
		EXPECT_EQ(F.Actor->GetComponents().size(), Operation == 0 ? Count - 1 : Operation == 1 ? Count + 1 : Count);
		EXPECT_TRUE(F.Actor->OwnsComponent(Child));
		EXPECT_FALSE(Child->IsRegistered());
		EXPECT_FALSE(Level->ContainsActor(F.Actor));
		if (Operation == 3) EXPECT_EQ(Child->GetAttachParent(), F.Actor->GetRootComponent());
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_EQ(F.Actor->GetComponents().size(), Count);
		EXPECT_EQ(F.Actor->OwnsComponent(Child), Operation != 1);
		EXPECT_EQ(Child->GetFName(), Name);
		EXPECT_FALSE(Child->IsRegistered());
		EXPECT_FALSE(Level->ContainsActor(F.Actor));
	}
}

TEST(FComponentMutationTests, CapturedLevelAndDetachedOwnerRestoreTheirOwnSnapshots)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Camera = Level->SpawnActor<ACameraActor>("Camera");
	ASSERT_NE(Camera, nullptr);
	{
		FScopedTransaction Scope("Edit component and detached level");
		ASSERT_TRUE(F.Editor.GetActorEditor()->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false}));
		ASSERT_TRUE(Level->RemoveActor(F.Actor));
		Level->SetFlags(EObjectFlags::Transactional);
		ASSERT_TRUE(Level->Modify(false));
		ASSERT_TRUE(Level->RemoveActor(Camera));
	}
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(Level->ContainsActor(Camera));
	EXPECT_FALSE(Level->ContainsActor(F.Actor));
}

TEST(FComponentMutationTests, AdditionHistoryRetainsRecordedComponentAndReleasesOuterOnlyChild)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	const auto Added = Editor->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false});
	ASSERT_TRUE(Added);
	EXPECT_EQ(Added->GetCreationMethod(), EComponentCreationMethod::Instance);
	auto* Payload = NewObject<DObject>(Added, "LatePayload");
	TWeakObjectPtr<DObject> WeakPayload(Payload);
	ASSERT_TRUE(F.Transactions->Undo());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(WeakPayload.IsValid());
	EXPECT_EQ(Added->GetCreationMethod(), EComponentCreationMethod::Instance);
	EXPECT_FALSE(F.Actor->OwnsComponent(Added));
	ASSERT_TRUE(F.Transactions->Redo());
	ASSERT_TRUE(F.Transactions->Undo());
	F.Transactions->Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(WeakPayload.IsValid());
}

TEST(FComponentMutationTests, SnapshotRetainsClearedAssetReferenceButNotItsOuterOnlySibling)
{
	FComponentFixture F;
	auto* Component = Cast<DStaticMeshComponent>(F.Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass(), "MeshComponent"));
	ASSERT_NE(Component, nullptr);
	TWeakObjectPtr<DStaticMesh> Mesh(NewObject<DStaticMesh>(Component, "RecordedMesh"));
	TWeakObjectPtr<DObject> Sibling(NewObject<DObject>(Component, "OuterOnly"));
	Component->SetStaticMesh(Mesh.Get());
	Component->SetFlags(EObjectFlags::Transactional);
	{
		FScopedTransaction Scope("Clear mesh");
		ASSERT_TRUE(Component->Modify(false));
		Component->SetStaticMesh(nullptr);
	}
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(Mesh.IsValid());
	EXPECT_FALSE(Sibling.IsValid());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_EQ(Component->GetStaticMesh(), Mesh.Get());
	ASSERT_TRUE(F.Transactions->Redo());
	F.Transactions->Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Mesh.IsValid());
}

TEST(FComponentMutationTests, DeletionSnapshotRetainsInstanceUntilHistoryIsDiscarded)
{
	FComponentFixture F;
	auto* Component = F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "TransientInstance");
	ASSERT_NE(Component, nullptr);
	Component->SetTransient(true);
	TWeakObjectPtr<DActorComponent> Recorded(Component);
	TWeakObjectPtr<DObject> Payload(NewObject<DObject>(Component, "Payload"));
	ASSERT_TRUE(F.Editor.GetActorEditor()->DeleteComponent(*F.Actor, Component, {false}));
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_FALSE(Payload.IsValid());
	ASSERT_TRUE(Recorded.IsValid());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(F.Actor->IsInstanceComponent(Component));
	EXPECT_TRUE(Component->HasAnyObjectFlags(EObjectFlags::Transient));
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_FALSE(F.Actor->OwnsComponent(Component));
	F.Transactions->Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Recorded.IsValid());
}

TEST(FComponentMutationTests, CreationCallbackSharesTheMembershipSnapshotTransaction)
{
	FComponentFixture F;
	auto* Witness = F.World->GetCurrentLevel()->SpawnActor<AStaticMeshActor>("NestedCapture");
	ASSERT_TRUE(Witness);
	Witness->SetFlags(EObjectFlags::Transactional);
	struct FResetProbes
	{
		~FResetProbes() { FStructuralTestLight::CreationProbe = {}; FStructuralTestLight::UnregisterProbe = {}; }
	} Reset;
	FStructuralTestLight::CreationProbe = [&](FStructuralTestLight&) {
		ASSERT_TRUE(Witness->Modify(false));
		Witness->SetHidden(true);
	};
	ASSERT_TRUE(F.Editor.GetActorEditor()->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false}));
	bool SawRemoval = false, SawCreation = false;
	FStructuralTestLight::UnregisterProbe = [&](FStructuralTestLight&) { SawRemoval = true; EXPECT_FALSE(Witness->IsHidden()); };
	FStructuralTestLight::CreationProbe = [&](FStructuralTestLight&) { SawCreation = true; EXPECT_TRUE(Witness->IsHidden()); };
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(SawRemoval);
	EXPECT_FALSE(Witness->IsHidden());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(SawCreation);
	EXPECT_TRUE(Witness->IsHidden());
}

TEST(FComponentMutationTests, CanceledCreationUnwindsBeforeReplacementRecording)
{
	FComponentFixture F;
	auto* Buffer = F.Transactions.Get();
	auto* Witness = F.World->GetCurrentLevel()->SpawnActor<AStaticMeshActor>("ReplacementWitness");
	ASSERT_TRUE(Witness);
	Witness->SetFlags(EObjectFlags::Transactional);
	{
		Durin::FScopedTransaction Before("Prior edit");
		ASSERT_TRUE(Witness->Modify(false));
		Witness->SetHidden(true);
	}
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_TRUE(Buffer->CanRedo());
	Durin::FScopedTransaction Outer("Canceled");
	const auto Original = Durin::GUndo->GetContext().TransactionId;
	struct FResetProbe { ~FResetProbe() { FStructuralTestLight::CreationProbe = {}; } } Reset;
	FStructuralTestLight::CreationProbe = [&](FStructuralTestLight&) { Outer.Cancel(); };
	auto Count = F.Actor->GetComponents().size();
	EXPECT_TRUE(F.Editor.GetActorEditor()->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false}));
	EXPECT_EQ(F.Actor->GetComponents().size(), Count + 1);
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_TRUE(Buffer->CanRedo());
	ASSERT_EQ(Buffer->Begin("test", "Replacement"), 0);
	const auto Replacement = Durin::GUndo->GetContext().TransactionId;
	EXPECT_NE(Replacement, Original);
	ASSERT_TRUE(Witness->Modify(false));
	Witness->SetHidden(true);
	Buffer->End();
	ASSERT_EQ(Buffer->GetUndoContext().TransactionId, Replacement);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_FALSE(Witness->IsHidden());
	EXPECT_EQ(F.Actor->GetComponents().size(), Count + 1);
}

TEST(FComponentMutationTests, ComponentDestroyedDuringCreationReturnsAbsent)
{
	FComponentFixture F;
	const auto Count = F.Actor->GetComponents().size();
	struct FResetProbe { ~FResetProbe() { FStructuralTestLight::CreationProbe = {}; } } Reset;
	bool Removed = false;
	FStructuralTestLight::CreationProbe = [&](FStructuralTestLight& Component) {
		Removed = Component.GetOwner()->DestroyInstanceComponent(&Component);
	};
	EXPECT_EQ(F.Editor.GetActorEditor()->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false}), nullptr);
	EXPECT_TRUE(Removed);
	EXPECT_EQ(F.Actor->GetComponents().size(), Count);
	EXPECT_FALSE(F.Transactions->IsActive());
}

TEST(FActorMutationTests, RootlessActorSnapshotNotifiesOutlinerAndReleasesOuterOnlyPayload)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	Tests::FActorHierarchyChangeObserver Hierarchy(*Level);
	auto* Added = F.Editor.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), "Rootless", {}, {false});
	ASSERT_NE(Added, nullptr);
	ASSERT_EQ(Added->GetRootComponent(), nullptr);
	TWeakObjectPtr<DObject> Payload(NewObject<DObject>(Added, "LateActorPayload"));
	EXPECT_TRUE(Hierarchy.Consume());
	ASSERT_TRUE(F.Transactions->Undo());
	EXPECT_TRUE(Hierarchy.Consume());
	EXPECT_FALSE(Level->ContainsActor(Added));
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_FALSE(Payload.IsValid());
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_TRUE(Hierarchy.Consume());
	EXPECT_EQ(Level->FindActorByName("Rootless"), Added);
	ASSERT_TRUE(F.Transactions->Undo());
	F.Transactions->Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Payload.IsValid());
}

TEST(FActorMutationTests, OversizedActorEditsStillPublishUndoableIdentity)
{
	FComponentFixture F;
	Durin::FTransBufferTestAccess::InitializeMemoryBudget(*F.Transactions.Get(), 1);
	auto* Editor = F.Editor.GetActorEditor();
	const auto Added = Editor->SpawnActor(*F.World->GetCurrentLevel(), AStaticMeshActor::StaticClass(), "Oversized", {}, {false});
	ASSERT_TRUE(Added);
	auto* Actor = Added;
	const FObjectKey ActorKey(Actor);
	EXPECT_TRUE(F.World->GetCurrentLevel()->ContainsActor(Actor));
	ASSERT_TRUE(F.Transactions->Undo());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(ActorKey.ResolveObjectPtr(), Actor);
	ASSERT_TRUE(F.Transactions->Redo());
	EXPECT_EQ(F.World->GetCurrentLevel()->FindActorByName("Oversized"), Actor);
}

TEST(FActorMutationTests, WorldClosingDuringActorRemovalCannotReportSuccess)
{
	FComponentFixture F;
	auto* Setup = F.Editor.GetActorEditor();
	ASSERT_TRUE(Setup->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false}));
	F.Transactions->Reset();
	auto* RecoveryHistory = F.Transactions.Get();
	auto* Editor = F.Editor.GetActorEditor();
	struct FResetProbe { ~FResetProbe() { FStructuralTestLight::UnregisterProbe = {}; } } Reset;
	FStructuralTestLight::UnregisterProbe = [&](FStructuralTestLight&) { F.World->BeginTearingDown(); };
	auto* Actor = F.Actor;
	const auto Result = Editor->DestroyActors(*F.World->GetCurrentLevel(), {&Actor, 1}, {false});
	EXPECT_FALSE(Result);
	EXPECT_TRUE(RecoveryHistory->CanTransact());
}

TEST(FActorMutationTests, LabelsReuseVisibleNamesAfterUndoWithoutReusingObjectIdentity)
{
    Durin::Tests::FActorEditorFixture F;
    auto* Level = F.GetWorld()->GetCurrentLevel();
    auto* Service = F.GetActorEditor();
    auto* First = Service->SpawnActor(*Level, AActor::StaticClass(), "Example", {}, {false});
    ASSERT_NE(First, nullptr);
    EXPECT_EQ(First->GetActorLabel(), "Example");
    ASSERT_TRUE(F.GetTransactions()->Undo());
    CollectGarbage(Durin::EObjectFlags::Standalone);
    EXPECT_FALSE(Level->ContainsActor(First));
    EXPECT_FALSE(Level->IsActorNameAvailable("Example"));
    EXPECT_EQ(Level->SpawnActor<AActor>("Example", ESpawnActorNameMode::RequiredReturnNull), nullptr);
    EXPECT_EQ(Service->SpawnActor(*Level, AActor::StaticClass(), "Example", {}, {false}, {}, ESpawnActorNameMode::RequiredReturnNull), nullptr);
    EXPECT_TRUE(F.GetTransactions()->CanRedo());
    auto* Second = Service->SpawnActor(*Level, AActor::StaticClass(), "Example", {}, {false});
    ASSERT_NE(Second, nullptr);
    EXPECT_NE(Second, First);
    EXPECT_EQ(Second->GetFName(), FName("Example_2"));
    EXPECT_EQ(Second->GetActorLabel(), "Example");
    ASSERT_TRUE(F.GetTransactions()->Undo());
    ASSERT_TRUE(F.GetTransactions()->Redo());
    EXPECT_TRUE(Level->ContainsActor(Second));
    EXPECT_EQ(Second->GetActorLabel(), "Example");
    auto* Runtime = Level->SpawnActor<AActor>("Example");
    ASSERT_NE(Runtime, nullptr);
    EXPECT_NE(Runtime->GetFName(), First->GetFName());
    EXPECT_NE(Runtime->GetFName(), Second->GetFName());
    EXPECT_EQ(Runtime->GetActorLabel(), "Example_2");
}

TEST(FActorMutationTests, LabelLookupTracksEditsReservationsAndRemovedActors)
{
    Durin::Tests::FActorEditorFixture F;
    auto* Level = F.GetWorld()->GetCurrentLevel();
    auto* First = Level->SpawnActor<AActor>("FirstLabel");
    auto* Second = Level->SpawnActor<AActor>("SecondLabel");
    ASSERT_TRUE(First && Second);
    EXPECT_EQ(Level->MakeUniqueActorLabel("FirstLabel"), "FirstLabel_2");
    ASSERT_TRUE(F.GetActorEditor()->SetActorLabel(*Level, First, "Shared", {false}));
    EXPECT_EQ(Level->MakeUniqueActorLabel("FirstLabel"), "FirstLabel");
    EXPECT_EQ(Level->MakeUniqueActorLabel("Shared", First), "Shared");
    ASSERT_TRUE(F.GetTransactions()->Undo());
    EXPECT_EQ(Level->MakeUniqueActorLabel("Shared"), "Shared");
    ASSERT_TRUE(F.GetTransactions()->Redo());
    EXPECT_EQ(Level->MakeUniqueActorLabel("Shared"), "Shared_2");
    ASSERT_TRUE(Second->SetActorLabel("Shared"));
    const std::array<std::string, 1> Reserved{"Shared_2"};
    EXPECT_EQ(Level->MakeUniqueActorLabel("Shared", First, Reserved), "Shared_3");
    ASSERT_TRUE(Level->RemoveActor(Second));
    EXPECT_EQ(Level->MakeUniqueActorLabel("Shared", First), "Shared");
    EXPECT_EQ(Level->MakeUniqueActorLabel("Shared", Second), "Shared_2");
    ASSERT_TRUE(Level->AddActor(Second));
    EXPECT_EQ(Level->MakeUniqueActorLabel("Shared", First), "Shared_2");
}

TEST(FActorMutationTests, LabelEditsAndDuplicationPreserveNamesAndReplayExactLabels)
{
    Durin::Tests::FActorEditorFixture F;
    auto* Level = F.GetWorld()->GetCurrentLevel();
    auto* Service = F.GetActorEditor();
    auto* First = Level->SpawnActor<AActor>("Internal");
    auto* Other = Level->SpawnActor<AActor>("Other");
    ASSERT_NE(First, nullptr); ASSERT_NE(Other, nullptr);
    const std::string Path = First->GetObjectPath();
    ASSERT_TRUE(Service->SetActorLabel(*Level, First, "Visible", {false}));
    EXPECT_EQ(First->GetObjectPath(), Path);
    EXPECT_EQ(First->GetActorLabel(), "Visible");
    const auto Head = F.GetTransactions()->GetUndoContext().TransactionId;
    ASSERT_TRUE(Service->SetActorLabel(*Level, First, "Visible", {false}));
    EXPECT_EQ(F.GetTransactions()->GetUndoContext().TransactionId, Head);
    EXPECT_FALSE(Service->SetActorLabel(*Level, First, "Denied", {true}));
    EXPECT_FALSE(Service->SetActorLabel(*Level, First, std::string("bad\0label", 9), {false}));
    ASSERT_TRUE(F.GetTransactions()->Undo()); EXPECT_EQ(First->GetActorLabel(), "Internal");
    ASSERT_TRUE(F.GetTransactions()->Redo()); EXPECT_EQ(First->GetActorLabel(), "Visible");
    ASSERT_TRUE(Service->SetActorLabel(*Level, Other, "Visible", {false}));
    EXPECT_EQ(Other->GetActorLabel(), "Visible_2");
    ASSERT_TRUE(Service->SetActorLabel(*Level, Other, "Visible", {false}, false));
    EXPECT_EQ(Other->GetActorLabel(), "Visible");
    AActor* Sources[] = {First, Other};
    const auto Copies = Service->DuplicateActors(*Level, Sources, {false});
    ASSERT_EQ(Copies.size(), 2u);
    EXPECT_EQ(Copies[0]->GetActorLabel(), "Visible_2");
    EXPECT_EQ(Copies[1]->GetActorLabel(), "Visible_3");
    ASSERT_TRUE(F.GetTransactions()->Undo());
    ASSERT_TRUE(F.GetTransactions()->Redo());
    EXPECT_EQ(Copies[1]->GetActorLabel(), "Visible_3");
    ASSERT_TRUE(Service->RenameActor(*Level, First, "RenamedInternal", {false}));
    EXPECT_EQ(First->GetActorLabel(), "Visible");
    EXPECT_NE(First->GetObjectPath(), Path);
    ASSERT_TRUE(F.GetTransactions()->Undo());
    EXPECT_EQ(First->GetObjectPath(), Path);
    EXPECT_EQ(First->GetActorLabel(), "Visible");
}

TEST(FActorMutationTests, UnspecifiedNamesIgnoreRequiredModeAndLegacyLabelsSurviveInternalRename)
{
    Durin::Tests::FActorEditorFixture F;
    auto* Level = F.GetWorld()->GetCurrentLevel();
    auto* First = Level->SpawnActor<AActor>();
    auto* Second = Level->SpawnActor<AActor>({}, ESpawnActorNameMode::RequiredReturnNull);
    ASSERT_NE(First, nullptr); ASSERT_NE(Second, nullptr);
    EXPECT_NE(First->GetFName(), Second->GetFName());
    auto* Third = F.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), {}, {}, {false}, {}, ESpawnActorNameMode::RequiredReturnNull);
    ASSERT_NE(Third, nullptr);
    auto* Legacy = NewObject<AActor>(Level, "Legacy");
    EXPECT_EQ(Legacy->GetActorLabel(), "Legacy");
    ASSERT_TRUE(Level->AddActor(Legacy));
    Durin::Tests::FActorHierarchyChangeObserver Changes(*Level);
    ASSERT_TRUE(F.GetActorEditor()->SetActorLabel(*Level, Legacy, "Legacy label", {false}));
    EXPECT_TRUE(Changes.Consume());
    ASSERT_TRUE(F.GetTransactions()->Undo());
    ASSERT_TRUE(F.GetActorEditor()->RenameActor(*Level, Legacy, "NewInternal", {false}));
    EXPECT_EQ(Legacy->GetActorLabel(), "Legacy");
    ASSERT_TRUE(F.GetTransactions()->Undo());
    EXPECT_EQ(Legacy->GetName(), "Legacy");
    EXPECT_EQ(Legacy->GetActorLabel(), "Legacy");
}

TEST(FActorMutationTests, LabelAndWholeObjectModifyComposeInEitherOrderWithoutCustomHistory)
{
    Durin::Tests::FActorEditorFixture F;
    auto* Level = F.GetWorld()->GetCurrentLevel();
    auto* Actor = Level->SpawnActor<AActor>("Original");
    ASSERT_NE(Actor, nullptr);
    {
        Durin::FScopedTransaction Scope("test", "Modify and label", nullptr);
        ASSERT_TRUE(F.GetActorEditor()->SetActorLabel(*Level, Actor, "Display", {false}));
        ASSERT_TRUE(Actor->Modify());
        Actor->SetHidden(true);
    }
    ASSERT_TRUE(F.GetTransactions()->Undo());
    EXPECT_FALSE(Actor->IsHidden());
    EXPECT_EQ(Actor->GetActorLabel(), "Original");
    ASSERT_TRUE(F.GetTransactions()->Redo());
    EXPECT_TRUE(Actor->IsHidden());
    EXPECT_EQ(Actor->GetActorLabel(), "Display");
    EXPECT_EQ(Actor->GetName(), "Original");
    ASSERT_EQ(F.GetTransactions()->GetQueueLength(), 1u);
    EXPECT_EQ(F.GetTransactions()->GetTransaction(0)->GetRecordCount(), 1u);
    {
        Durin::FScopedTransaction Scope("test", "Modify then label", nullptr);
        ASSERT_TRUE(Actor->Modify()); Actor->SetHidden(false);
        ASSERT_TRUE(F.GetActorEditor()->SetActorLabel(*Level, Actor, "Next", {false}));
    }
    ASSERT_TRUE(F.GetTransactions()->Undo()); EXPECT_TRUE(Actor->IsHidden()); EXPECT_EQ(Actor->GetActorLabel(), "Display");
    ASSERT_TRUE(F.GetTransactions()->Redo()); EXPECT_FALSE(Actor->IsHidden()); EXPECT_EQ(Actor->GetActorLabel(), "Next");
}

TEST(FActorMutationTests, OrdinaryNameLabelAndTagsShareOneRecordAfterStructuralCreation)
{
    Durin::Tests::FActorEditorFixture F;
    auto* Level = F.GetWorld()->GetCurrentLevel();
    AActor* Actor = nullptr;
    {
        Durin::FScopedTransaction Scope("test", "Create and edit", nullptr);
        Actor = F.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), "Created", {}, {false}); ASSERT_NE(Actor, nullptr);
        ASSERT_TRUE(F.GetActorEditor()->SetActorLabel(*Level, Actor, "Display", {false}));
        ASSERT_TRUE(F.GetActorEditor()->RenameActor(*Level, Actor, "Internal", {false}));
        auto* Tags = Actor->GetClass()->FindPropertyByName("Tags"); ASSERT_NE(Tags, nullptr);
        static_cast<std::vector<FName>*>(Tags->GetValuePtr(Actor))->push_back("PersistentMarker");
    }
    EXPECT_EQ(F.GetTransactions()->GetTransaction(0)->GetRecordCount(), 2u);
    ASSERT_TRUE(F.GetTransactions()->Undo()); EXPECT_FALSE(Level->ContainsActor(Actor));
    ASSERT_TRUE(Actor->SetActorLabel("Outside history"));
    for (int32 Index = 0; Index < 3; ++Index)
    {
        ASSERT_TRUE(F.GetTransactions()->Redo()); EXPECT_TRUE(Level->ContainsActor(Actor));
        EXPECT_EQ(Actor->GetName(), "Internal"); EXPECT_EQ(Actor->GetActorLabel(), "Display");
        auto* Tags = Actor->GetClass()->FindPropertyByName("Tags");
        EXPECT_EQ(*static_cast<std::vector<FName>*>(Tags->GetValuePtr(Actor)), std::vector<FName>{"PersistentMarker"});
        ASSERT_TRUE(F.GetTransactions()->Undo()); EXPECT_FALSE(Level->ContainsActor(Actor));
    }
}

TEST(FActorMutationTests, LabelAndModifyComposeWithLaterComponentPublication)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Level = F.World->GetCurrentLevel();
	DActorComponent* Added = nullptr;
	{
		Durin::FScopedTransaction Scope("test", "Label then component", nullptr);
		ASSERT_TRUE(Editor->SetActorLabel(*Level, F.Actor, "Display", {false}));
		ASSERT_TRUE(F.Actor->Modify());
		F.Actor->SetHidden(true);
		Added = Editor->AddComponent(*F.Actor, FStructuralTestLight::StaticClass(), nullptr, {false});
		ASSERT_NE(Added, nullptr);
		EXPECT_FALSE(Added->GetFName().IsNone());
	}
	for (int32 Index = 0; Index < 3; ++Index)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_EQ(F.Actor->GetActorLabel(), "Owner");
		EXPECT_FALSE(F.Actor->IsHidden());
		EXPECT_FALSE(F.Actor->OwnsComponent(Added));
		EXPECT_FALSE(Added->IsRegistered());
		CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_EQ(F.Actor->GetActorLabel(), "Display");
		EXPECT_TRUE(F.Actor->IsHidden());
		EXPECT_TRUE(F.Actor->OwnsComponent(Added));
		EXPECT_TRUE(Added->IsRegistered());
		EXPECT_EQ(std::ranges::count(F.Actor->GetInstanceComponents(), TObjectPtr<DActorComponent>(Added)), 1);
	}
}

TEST(FActorMutationTests, OrdinaryFieldsAndMultipleMembershipTransitionsShareOneScope)
{
	FComponentFixture F;
	auto* Editor = F.Editor.GetActorEditor();
	DActorComponent* First = nullptr;
	DActorComponent* Last = nullptr;
	{
		Durin::FScopedTransaction Scope("test", "Fields and membership", nullptr);
		ASSERT_TRUE(Editor->SetActorLabel(*F.World->GetCurrentLevel(), F.Actor, "Display", {false}));
		First = Editor->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false});
		Last = Editor->AddComponent(*F.Actor, DSceneComponent::StaticClass(), nullptr, {false});
		ASSERT_NE(First, nullptr);
		ASSERT_NE(Last, nullptr);
		ASSERT_TRUE(Editor->DeleteComponent(*F.Actor, First, {false}));
	}
	for (int32 Index = 0; Index < 3; ++Index)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_TRUE(F.Actor->GetInstanceComponents().empty());
		EXPECT_FALSE(F.Actor->OwnsComponent(First));
		EXPECT_FALSE(F.Actor->OwnsComponent(Last));
		CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_TRUE(F.Transactions->Redo());
		ASSERT_EQ(F.Actor->GetInstanceComponents().size(), 1u);
		EXPECT_EQ(F.Actor->GetInstanceComponents().front().Get(), Last);
		EXPECT_FALSE(F.Actor->OwnsComponent(First));
		EXPECT_TRUE(F.Actor->OwnsComponent(Last));
		EXPECT_TRUE(Last->IsRegistered());
	}
}

TEST(FComponentMutationTests, OrdinaryRenameAndLaterReparentShareOneScope)
{
	FComponentFixture F;
	auto* Moving = Cast<DSceneComponent>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Moving"));
	auto* Parent = Cast<DSceneComponent>(F.Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
	auto* Before = Moving->GetAttachParent();
	{
		Durin::FScopedTransaction Scope("test", "Rename then reparent", nullptr);
		ASSERT_TRUE(F.Editor.GetActorEditor()->RenameComponent(*F.Actor, Moving, "Renamed", {false}));
		ASSERT_TRUE(F.Editor.GetActorEditor()->ReparentComponent(*F.Actor, Moving, Parent, {false}));
	}
	for (int32 Index = 0; Index < 3; ++Index)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_EQ(Moving->GetName(), "Moving");
		EXPECT_EQ(Moving->GetAttachParent(), Before);
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_EQ(Moving->GetName(), "Renamed");
		EXPECT_EQ(Moving->GetAttachParent(), Parent);
		EXPECT_EQ(std::ranges::count(Parent->GetAttachChildren(), TObjectPtr<DSceneComponent>(Moving)), 1);
	}
}

TEST(FActorMutationTests, LabelRootModifyAndLaterAttachmentShareOneScope)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Parent = Level->SpawnActor<AStaticMeshActor>("Parent");
	const auto Before = F.Actor->GetActorTransform();
	{
		Durin::FScopedTransaction Scope("test", "Label then attachment", nullptr);
		ASSERT_TRUE(F.Editor.GetActorEditor()->SetActorLabel(*Level, F.Actor, "Display", {false}));
		std::array<AActor*, 1> Actors{F.Actor};
		ASSERT_TRUE(F.Editor.GetActorEditor()->AttachActors(*Level, Actors, Parent, EAttachmentTransformRule::KeepWorld, {false}));
	}
	for (int32 Index = 0; Index < 3; ++Index)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_EQ(F.Actor->GetActorLabel(), "Owner");
		EXPECT_EQ(F.Actor->GetAttachParentActor(), nullptr);
		EXPECT_EQ(F.Actor->GetActorTransform().Translation, Before.Translation);
		EXPECT_EQ(F.Actor->GetActorTransform().Rotation, Before.Rotation);
		EXPECT_EQ(F.Actor->GetActorTransform().Scale3D, Before.Scale3D);
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_EQ(F.Actor->GetActorLabel(), "Display");
		EXPECT_EQ(F.Actor->GetAttachParentActor(), Parent);
		EXPECT_EQ(std::ranges::count(Parent->GetRootComponent()->GetAttachChildren(),
			TObjectPtr<DSceneComponent>(F.Actor->GetRootComponent())), 1);
	}
}

TEST(FActorMutationTests, LevelModifyAndActorPublicationShareOneScope)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	AActor* Added = nullptr;
	{
		Durin::FScopedTransaction Scope("test", "Level and publication", nullptr);
		Level->SetFlags(EObjectFlags::Transactional);
		ASSERT_TRUE(Level->Modify(false));
		Added = F.Editor.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), "Added", {}, {false});
		ASSERT_NE(Added, nullptr);
	}
	for (int32 Index = 0; Index < 3; ++Index)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_FALSE(Level->ContainsActor(Added));
		EXPECT_FALSE(Added->PrimaryActorTick.IsTickFunctionRegistered());
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_TRUE(Level->ContainsActor(Added));
		EXPECT_TRUE(Added->PrimaryActorTick.IsTickFunctionRegistered());
		EXPECT_EQ(std::ranges::count(Level->GetActors(), TObjectPtr<AActor>(Added)), 1);
	}
}

TEST(FActorMutationTests, LevelHistoryPreservesActorsAddedOutsideTheRecording)
{
	FComponentFixture F;
	auto* Level = F.World->GetCurrentLevel();
	auto* Added = F.Editor.GetActorEditor()->SpawnActor(*Level, AActor::StaticClass(), "Managed", {}, {false});
	ASSERT_NE(Added, nullptr);
	auto* External = Level->SpawnActor<AActor>("External");
	ASSERT_NE(External, nullptr);
	External->ClearFlags(EObjectFlags::Transactional);
	for (int32 Index = 0; Index < 3; ++Index)
	{
		ASSERT_TRUE(F.Transactions->Undo());
		EXPECT_FALSE(Level->ContainsActor(Added));
		EXPECT_TRUE(Level->ContainsActor(External));
		EXPECT_TRUE(External->PrimaryActorTick.IsTickFunctionRegistered());
		ASSERT_TRUE(F.Transactions->Redo());
		EXPECT_TRUE(Level->ContainsActor(Added));
		EXPECT_TRUE(Level->ContainsActor(External));
		EXPECT_EQ(std::ranges::count(Level->GetActors(), TObjectPtr<AActor>(External)), 1);
	}
}

TEST(FActorMutationTests, InitialLabelIsPreparationOnlyAndRenameComposesWithEarlierModify)
{
    Durin::Tests::FActorEditorFixture F;
    auto* Level = F.GetWorld()->GetCurrentLevel();
    auto* Actor = Level->SpawnActor<AActor>("Original"); ASSERT_NE(Actor, nullptr);
    EXPECT_FALSE(Actor->SetInitialActorLabel("Rejected")); EXPECT_EQ(Actor->GetActorLabel(), "Original");
    Durin::Tests::FActorHierarchyChangeObserver Changes(*Level);
    {
        Durin::FScopedTransaction Scope("test", "Modify and rename", nullptr);
        ASSERT_TRUE(Actor->Modify()); Actor->SetHidden(true);
        ASSERT_TRUE(F.GetActorEditor()->RenameActor(*Level, Actor, "NewInternal", {false}));
    }
    EXPECT_EQ(F.GetTransactions()->GetTransaction(0)->GetRecordCount(), 1u);
    ASSERT_TRUE(F.GetTransactions()->Undo()); EXPECT_EQ(Actor->GetName(), "Original"); EXPECT_FALSE(Actor->IsHidden());
    EXPECT_TRUE(Changes.Consume());
    ASSERT_TRUE(F.GetTransactions()->Redo()); EXPECT_EQ(Actor->GetName(), "NewInternal"); EXPECT_TRUE(Actor->IsHidden());
    EXPECT_EQ(Actor->GetActorLabel(), "Original");
}
