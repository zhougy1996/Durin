#include "Components/SceneComponent.h"
#include "Serialization/BinaryArchiveFormatter.h"
#include "Components/ShapeComponent.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionGrid.h"
#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeHashSet.h"
#include "DObject/Archive.h"
#include "DObject/DObjectArray.h"
#include "Editor/ActorHierarchyChangeTestSupport.h"
#include "Asset/Load.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "WorldTestSupport.h"
#include "Engine/ActorIterator.h"
#include "DObject/Package.h"
#include "Engine/ComponentInstanceDataCache.h"
#include "ScopedSuspendRerunConstructionScripts.h"
#include "Components/SplineComponent.h"
#include "Actors/GameMode.h"
#include "Actors/PlayerController.h"
#include "Actors/PostProcessVolume.h"
#include "Actors/SplineMeshActor.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/DObjectGlobals.h"
#include "WorldLevelTestAccess.h"

namespace
{
	class FNativeConstructionTestActor final : public Durin::AActor
	{
	public:
		explicit FNativeConstructionTestActor(const Durin::FObjectInitializer& Initializer)
			: AActor(Initializer)
		{
			Root = CreateDefaultComponent<Durin::DSceneComponent>("Root");
			SetRootComponent(Root);
		}

		Durin::FWeakObjectPtr WeakTarget;
		auto Serialize(Durin::FStructuredArchive::FRecord& Record) -> void override
		{
			auto& Ar = Record.GetArchive();
			AActor::Serialize(Record);
			if (Ar.GetPurpose() == Durin::EArchivePurpose::Duplicate)
				SerializeField(Record, {StaticClass()->GetQualifiedName(), "WeakTarget", Durin::FArchiveLogicalTypeDescriptor::WeakObject()}, WeakTarget);
		}

		std::vector<std::pair<Durin::FActorGeneratedComponentKey, Durin::DClass*>> Desired;
		std::vector<Durin::DActorComponent*> Acquired;
		std::vector<bool> OwnedDuringConstruction;
		bool bAcquireFirstTwice = false;
		bool bUseAutomaticSourceKeys = false;
		bool bReconstructOnBeginPlay = false, bOutputStableDuringBeginPlay = false;
		bool bRequestAgain = false;
		uint32 ConstructionCalls = 0;
		static inline std::function<void()> NextConstruction;
		Durin::AActor* OtherActorToEdit = nullptr;
		std::optional<Durin::FVector3> ConstructionLocation;

	protected:
		auto BeginPlay() -> void override
		{
			if (bReconstructOnBeginPlay)
			{
				bReconstructOnBeginPlay = false;
				const auto Before = Acquired;
				RerunConstructionScripts();
				bOutputStableDuringBeginPlay = Acquired == Before;
			}
			AActor::BeginPlay();
		}
		auto OnConstruction(const Durin::FTransform&) -> void override
		{
			++ConstructionCalls;
			if (auto Callback = std::exchange(NextConstruction, {})) Callback();
			if (OtherActorToEdit) OtherActorToEdit->SetActorLabel("Edited during construction");
			Acquired.clear();
			OwnedDuringConstruction.clear();
			for (const auto& [Key, Class] : Desired)
			{
				Durin::DActorComponent* Component = bUseAutomaticSourceKeys
					? AddComponentByClass(Class, false, Durin::FTransform(), true)
					: AddComponentByClass(Class, false, Durin::FTransform(), true, Key, "Generated");
				if (ConstructionLocation) if (auto* Scene = Durin::Cast<Durin::DSceneComponent>(Component)) Scene->SetRelativeLocation(*ConstructionLocation);
				Acquired.push_back(Component);
				OwnedDuringConstruction.push_back(OwnsComponent(Component));
				FinishAddComponent(Component, false, Durin::FTransform());
			}
			if (bAcquireFirstTwice && !Desired.empty())
				AddComponentByClass(Desired.front().second, false, Durin::FTransform(), false, Desired.front().first, "Duplicate");
			if (bRequestAgain)
			{
				bRequestAgain = false;
				RerunConstructionScripts();
			}

		}

	private:
		Durin::DSceneComponent* Root = nullptr;
	};

	auto MakeNativeConstructionTestClass() -> std::unique_ptr<Durin::DClass>
	{
		auto Constructor = [](const Durin::FObjectInitializer& Initializer) {
			new (Initializer.GetObj()) FNativeConstructionTestActor(Initializer);
		};
		auto Class = std::make_unique<Durin::DClass>(Durin::EC_StaticConstructor,
			"NativeConstructionTestActor", static_cast<uint32>(sizeof(FNativeConstructionTestActor)),
			static_cast<uint32>(alignof(FNativeConstructionTestActor)), Durin::EObjectFlags::Transient,
			Durin::EClassFlags::None, Durin::EClassCastFlags::DClass, Constructor);
		Class->SetSuperStructBase(Durin::AActor::StaticClass());
		return Class;
	}

	auto MakeGeneratedKey(uint32 Value) -> Durin::FActorGeneratedComponentKey
	{
		return {"TestGenerated", Durin::FGuid(0x44555249, 0x4E47454E, 0, Value)};
	}
}

namespace
{
	auto VolumeExposure(const Durin::DWorld& World, Durin::FVector3 Location = Durin::FVector3(0.)) -> float
	{
		Durin::FSceneView View;
		World.AddPostProcessingSettings(Location, View);
		return View.Settings.PostProcess.ExposureEV;
	}
}

TEST(FWorldActorTests, StreamingBoundsFollowOwnedGeometryWithoutRegistration)
{
	using namespace Durin;
	auto* Level = NewObject<DWorld>()->InitializePersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Geometry");
	auto* Root = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
	ASSERT_TRUE(Root && Actor->SetRootComponent(Root));
	ASSERT_TRUE(Actor->SetActorLocation({10., 20., 30.}));
	EXPECT_EQ(Actor->GetStreamingBounds().Min, FVector3(10., 20., 30.));
	auto* Box = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Box"));
	ASSERT_TRUE(Box && Box->SetBoxHalfExtent({1., 2., 3.}));
	ASSERT_TRUE(Box->AttachToComponent(Root));
	FTransform Offset;
	Offset.Translation = {6., 0., 0.};
	Offset.Rotation = glm::angleAxis(glm::radians(90.), FVector3(0., 0., 1.));
	Offset.Scale3D = {-3., 2., 1.};
	Box->SetRelativeTransform(Offset);
	const auto Bounds = Actor->GetStreamingBounds();
	EXPECT_NEAR(Bounds.Min.x, 12., 1.e-9);
	EXPECT_NEAR(Bounds.Max.x, 20., 1.e-9);
	EXPECT_NEAR(Bounds.Min.y, 17., 1.e-9);
	EXPECT_NEAR(Bounds.Max.y, 23., 1.e-9);
	EXPECT_EQ(Bounds.Min.z, 27.);
	EXPECT_EQ(Bounds.Max.z, 33.);
	auto* Other = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Other"));
	ASSERT_TRUE(Other && Other->AttachToComponent(Root, EAttachmentTransformRule::SnapToTarget));
	EXPECT_EQ(Actor->GetStreamingBounds().Min.x, 9.5);
	Other->SetFlags(EObjectFlags::Transient);
	EXPECT_NEAR(Actor->GetStreamingBounds().Min.x, 12., 1.e-9);
	ASSERT_TRUE(Actor->SetActorLocation({40., 20., 30.}));
	EXPECT_NEAR(Actor->GetStreamingBounds().Min.x, 42., 1.e-9);
}

TEST(FWorldActorTests, PostProcessVolumeUsesWorldDistanceBeforePlay)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Volume = World->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(Volume);
	auto* Box = Volume->GetBox();
	ASSERT_TRUE(Box && Box->IsRegistered());
	EXPECT_EQ(Box->GetCollisionEnabled(), ECollisionEnabled::NoCollision);
	EXPECT_FALSE(Box->GetGenerateOverlapEvents());
	ASSERT_TRUE(Box->SetBoxHalfExtent({1., 2., 3.}));
	Volume->Settings.bOverride_ExposureEV = true;
	Volume->Settings.ExposureEV = 1.f;
	Volume->BlendWeight = .8f;
	EXPECT_FLOAT_EQ(VolumeExposure(*World), .8f);
	EXPECT_FLOAT_EQ(VolumeExposure(*World, {1, 0, 0}), .8f);
	EXPECT_FLOAT_EQ(VolumeExposure(*World, {26, 0, 0}), .6f);
	EXPECT_EQ(VolumeExposure(*World, {101, 0, 0}), 0.f);
	EXPECT_EQ(VolumeExposure(*World, {102, 0, 0}), 0.f);
	double Distance;
	EXPECT_FALSE(Volume->EncompassesPoint({4, 6, 3}, 4., &Distance));
	EXPECT_DOUBLE_EQ(Distance, 5.);
	EXPECT_TRUE(Volume->EncompassesPoint({4, 6, 3}, 5.));
	Volume->BlendRadius = .5;
	EXPECT_FLOAT_EQ(VolumeExposure(*World, {1.5, 0, 0}), .8f);
	EXPECT_EQ(VolumeExposure(*World, {1.51, 0, 0}), 0.f);
	Volume->BlendRadius = 1.;
	EXPECT_FLOAT_EQ(VolumeExposure(*World, {1.5, 0, 0}), .4f);
	Volume->BlendRadius = 0.;
	EXPECT_EQ(VolumeExposure(*World, {1.01, 0, 0}), 0.f);
	EXPECT_FLOAT_EQ(VolumeExposure(*World, {1, 0, 0}), .8f);
	Box->SetWorldScale3D({-2., 3., 1.});
	Box->SetWorldRotation(glm::angleAxis(glm::radians(90.), FVector3(0., 0., 1.)));
	Box->SetWorldLocation({50., 0., 0.});
	EXPECT_NEAR(Volume->GetProperties().Size, 288., 1.e-8);
	EXPECT_FALSE(Volume->EncompassesPoint({59, 6, 0}, 0., &Distance));
	EXPECT_NEAR(Distance, 5., 1.e-8);
	EXPECT_EQ(VolumeExposure(*World), 0.f);
	EXPECT_FLOAT_EQ(VolumeExposure(*World, {55, 0, 0}), .8f);
	const auto Invalid = std::numeric_limits<float>::quiet_NaN();
	Volume->BlendRadius = Invalid;
	EXPECT_EQ(VolumeExposure(*World, {50, 0, 0}), 0.f);
	Volume->SetUnbound(true);
	Volume->BlendWeight = 2.f;
	EXPECT_EQ(VolumeExposure(*World), 1.f);
	EXPECT_EQ(VolumeExposure(*World, {Invalid, 0, 0}), 0.f);
	Volume->bEnabled = false;
	EXPECT_EQ(VolumeExposure(*World), 0.f);
	Volume->bEnabled = true;
	Volume->BlendWeight = Invalid;
	EXPECT_EQ(VolumeExposure(*World), 0.f);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldActorTests, PostProcessVolumeOrderAndRegistrationAreWorldLocal)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Other = CreateWorld();
	auto* A = World->SpawnActor<APostProcessVolume>();
	auto* B = World->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(A && B);
	ASSERT_NE(A->GetActorGuid(), B->GetActorGuid());
	if (B->GetActorGuid() < A->GetActorGuid()) std::swap(A, B);
	A->Settings.bOverride_ExposureEV = B->Settings.bOverride_ExposureEV = true;
	A->Settings.ExposureEV = 2.f;
	B->Settings.ExposureEV = 4.f;
	A->BlendWeight = B->BlendWeight = .5f;
	EXPECT_EQ(VolumeExposure(*World), 2.5f);
	for (auto* Volume : {B, A, A, B})
	{
		World->AddPostProcessVolume(*Volume);
		EXPECT_EQ(VolumeExposure(*World), 2.5f);
	}
	Other->AddPostProcessVolume(*A);
	EXPECT_EQ(VolumeExposure(*Other), 0.f);
	B->GetBox()->SetWorldScale3D(FVector3(2.));
	EXPECT_EQ(VolumeExposure(*World), 2.5f);
	B->RefreshRegistration();
	EXPECT_EQ(VolumeExposure(*World), 2.f);
	A->SetUnbound(true);
	EXPECT_EQ(VolumeExposure(*World), 2.5f);
	A->SetPriority(1.f);
	EXPECT_EQ(VolumeExposure(*World), 2.f);
	B->GetBox()->UnregisterComponent();
	EXPECT_EQ(VolumeExposure(*World), 1.f);
	B->GetBox()->RegisterComponent();
	EXPECT_EQ(VolumeExposure(*World), 2.f);
	ASSERT_TRUE(World->DestroyActor(A));
	EXPECT_EQ(VolumeExposure(*World), 2.f);
	ASSERT_TRUE(World->DestroyActor(B));
	EXPECT_EQ(VolumeExposure(*World), 0.f);
	MarkObjectHierarchyAsGarbage(World);
	MarkObjectHierarchyAsGarbage(Other);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldActorTests, PostProcessVolumeClonesRegisterOnlyInTheirVisibleLevel)
{
	using namespace Durin;
	auto* Editor = CreateWorld(nullptr, EWorldType::Editor);
	auto* Play = CreateWorld(nullptr, EWorldType::PIE);
	auto* Source = Editor->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(Source);
	Source->Settings.bOverride_ExposureEV = true;
	Source->Settings.ExposureEV = 3.f;
	std::unordered_map<DObject*, DObject*> Copies;
	const auto Copy = StaticDuplicateObjectEx({.SourceObject = Source->GetLevel(), .DestOuter = Play,
		.DestName = "PlayLevel", .CreatedObjects = &Copies, .DuplicateMode = EDuplicateMode::PIE});
	ASSERT_TRUE(Copy.has_value());
	auto* Clone = Cast<APostProcessVolume>(Copies.at(Source));
	ASSERT_TRUE(Clone);
	EXPECT_EQ(Clone->GetActorGuid(), Source->GetActorGuid());
	EXPECT_EQ(VolumeExposure(*Play), 0.f);
	auto* Child = Clone->GetLevel();
	FWorldLevelTestAccess::Attach(*Play, Child);
	Clone->GetBox()->RegisterComponent();
	EXPECT_EQ(VolumeExposure(*Play), 3.f);
	Clone->Settings.ExposureEV = 1.f;
	EXPECT_EQ(VolumeExposure(*Editor), 3.f);
	EXPECT_EQ(VolumeExposure(*Play), 1.f);
	for (int Cycle = 0; Cycle < 3; ++Cycle)
	{
		EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Play), 1u);
		Clone->GetBox()->UnregisterComponent();
		EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Play), 0u);
		EXPECT_EQ(VolumeExposure(*Play), 0.f);
		Clone->GetBox()->RegisterComponent();
		EXPECT_EQ(VolumeExposure(*Play), 1.f);
	}
	FWorldLevelTestAccess::Detach(*Play, Child);
	EXPECT_EQ(VolumeExposure(*Play), 0.f);
	Clone->GetBox()->UnregisterComponent();
	EXPECT_EQ(FWorldLevelTestAccess::VolumeCount(*Play), 0u);
	MarkObjectHierarchyAsGarbage(Editor);
	MarkObjectHierarchyAsGarbage(Play);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldActorTests, PIELeavesUnselectedWorldTargetsUnboundAndRejectsHardEscapes)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto Class = MakeNativeConstructionTestClass();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(World->SpawnActor(Class.get(), "Selected"));
	auto* Other = World->SpawnActor<AStaticMeshActor>("Outside");
	ASSERT_TRUE(Actor && Other);
	Actor->WeakTarget.SetObject(Other->GetRootComponent());
	auto* Destination = World->GetCurrentLevel();
	const auto Copy = StaticDuplicateObjectEx({.SourceObject = Actor, .DestOuter = Destination,
		.DuplicateMode = EDuplicateMode::PIE});
	ASSERT_TRUE(Copy) << ToString(Copy.error());
	EXPECT_FALSE(static_cast<FNativeConstructionTestActor*>(*Copy)->WeakTarget.Get());
	ASSERT_TRUE(Actor->AttachToActor(Other));
	const auto Failed = StaticDuplicateObjectEx({.SourceObject = Actor, .DestOuter = Destination,
		.DestName = "Attached", .DuplicateMode = EDuplicateMode::PIE});
	ASSERT_FALSE(Failed);
	EXPECT_EQ(Failed.error().ArchiveCode, EArchiveFailureCode::InvalidObjectReference);
	EXPECT_TRUE(IsValid(*Copy));
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldActorTests, PIEVisitsUnreferencedNativeComponentsButSkipsGeneratedComponents)
{
	using namespace Durin;
	// Inspect the explicit PIE edges independently of other serialized references.
	struct FComponentWriter final : FObjectMemoryWriter
	{
		explicit FComponentWriter(FByteBuffer& Bytes) : FObjectMemoryWriter(Bytes, EArchivePurpose::Duplicate)
		{
			SetDuplicateMode(EDuplicateMode::PIE);
		}
		auto SerializeObjectReference(DObject*& Value) -> void override { References.push_back(Value); }
		std::vector<DObject*> References;
	};

	auto* World = CreateWorld();
	auto Class = MakeNativeConstructionTestClass();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(World->SpawnActor(Class.get(), "Constructed"));
	ASSERT_NE(Actor, nullptr);
	Actor->Desired = {{MakeGeneratedKey(1), DSceneComponent::StaticClass()}};
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	ASSERT_EQ(Actor->Acquired.size(), 1u);
	auto* Loose = NewObject<DSceneComponent>(Actor, "Loose");
	ASSERT_TRUE(Actor->OwnsComponent(Loose));
	FByteBuffer Bytes;
	FComponentWriter Writer(Bytes);
	{
		auto Scope = Writer.EnterObject(*Actor);
		Durin::FBinaryArchiveFormatter Formatter(Writer);
		Durin::SerializeObject(Formatter, *Actor);
	}
	ASSERT_FALSE(Writer.IsError());
	EXPECT_EQ(std::ranges::count(Writer.References, Loose), 1);
	EXPECT_EQ(std::ranges::count(Writer.References, Actor->Acquired.front()), 0);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldActorTests, PIELevelReusesStaticActorConstructionAndRebuildsSplineOnce)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Level = World->GetCurrentLevel();
	auto* Parent = World->SpawnActor<AStaticMeshActor>("Parent");
	auto* Child = World->SpawnActor<ACameraActor>("Child");
	auto* Spline = World->SpawnActor<ASplineMeshActor>("Spline");
	ASSERT_TRUE(Parent && Child && Spline);
	auto* Loose = NewObject<DSceneComponent>(Parent, "Loose");
	Loose->SetRelativeLocation({5., 6., 7.});
	ASSERT_TRUE(Child->AttachToActor(Parent));
	ASSERT_TRUE(Parent->SetActorLocation({12., 4., 3.}));
	std::unordered_map<DObject*, DObject*> Copies;
	const auto Play = StaticDuplicateObjectEx({.SourceObject = Level, .DestOuter = World,
		.DestName = "PlayLevel", .CreatedObjects = &Copies, .DuplicateMode = EDuplicateMode::PIE});
	ASSERT_TRUE(Play.has_value());
	auto* PlayParent = Cast<AStaticMeshActor>(Copies.at(Parent));
	auto* PlayChild = Cast<ACameraActor>(Copies.at(Child));
	auto* PlaySpline = Cast<ASplineMeshActor>(Copies.at(Spline));
	ASSERT_TRUE(PlayParent && PlayChild && PlaySpline);
	EXPECT_TRUE(Parent->GetActorGuid().IsValid());
	EXPECT_EQ(PlayParent->GetActorGuid(), Parent->GetActorGuid());
	EXPECT_EQ(PlayChild->GetActorGuid(), Child->GetActorGuid());
	EXPECT_EQ(PlayParent->GetConstructionGeneration(), 0u);
	EXPECT_EQ(PlayChild->GetConstructionGeneration(), 0u);
	EXPECT_EQ(PlaySpline->GetConstructionGeneration(), 1u);
	EXPECT_EQ(PlayParent->GetRootComponent(), Copies.at(Parent->GetRootComponent()));
	EXPECT_TRUE(PlayParent->OwnsComponent(PlayParent->GetRootComponent()));
	auto* PlayLoose = Cast<DSceneComponent>(Copies.at(Loose));
	ASSERT_NE(PlayLoose, nullptr);
	EXPECT_NE(PlayLoose, Loose);
	EXPECT_TRUE(PlayParent->OwnsComponent(PlayLoose));
	EXPECT_EQ(PlayLoose->GetRelativeLocation(), Loose->GetRelativeLocation());
	EXPECT_EQ(PlayParent->GetComponents().size(), Parent->GetComponents().size());
	EXPECT_EQ(PlayChild->GetRootComponent()->GetAttachParent(), PlayParent->GetRootComponent());
	EXPECT_EQ(std::ranges::count_if(PlayParent->GetRootComponent()->GetAttachChildren(),
		[&](const auto& Component) { return Component.Get() == PlayChild->GetRootComponent(); }), 1);
	ExpectVectorNear(PlayChild->GetActorTransform().Translation, Child->GetActorTransform().Translation);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldActorTests, LevelDuplicationRunsActorConstructionOnceAfterComponents)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Mesh = World->SpawnActor<AStaticMeshActor>("Mesh");
	auto* Spline = World->SpawnActor<ASplineMeshActor>("Spline");
	ASSERT_TRUE(Mesh && Spline);
	ASSERT_TRUE(Spline->AttachToActor(Mesh));
	for (const auto Mode : {EDuplicateMode::Normal, EDuplicateMode::Instancing})
	{
		std::unordered_map<DObject*, DObject*> Copies;
		const auto Result = StaticDuplicateObjectEx({.SourceObject = World->GetCurrentLevel(), .DestOuter = World,
			.CreatedObjects = &Copies, .DuplicateMode = Mode});
		ASSERT_TRUE(Result) << ToString(Result.error());
		auto* MeshCopy = Cast<AStaticMeshActor>(Copies.at(Mesh));
		auto* SplineCopy = Cast<ASplineMeshActor>(Copies.at(Spline));
		ASSERT_TRUE(MeshCopy && SplineCopy);
		EXPECT_EQ(MeshCopy->GetConstructionGeneration(), 1u);
		EXPECT_EQ(SplineCopy->GetConstructionGeneration(), 1u);
		EXPECT_EQ(SplineCopy->GetAttachParentActor(), MeshCopy);
	}
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldActorTests, StreamedPlayerStartPlacesBootstrapAndRestartInPersistentLevel)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Root = World->GetPersistentLevel();
	auto* Child = NewObject<DLevel>(World, "StartInstance");
	FWorldLevelTestAccess::Attach(*World, Child);
	auto* Start = Child->SpawnActor<APlayerStart>("OnlyStart");
	ASSERT_TRUE(Start && Start->SetActorLocation({85., 0., 0.}));
	FActorRange RootStarts(World, {.ActorClass = APlayerStart::StaticClass(), .bRequireCurrentLevel = true});
	EXPECT_EQ(RootStarts.begin(), RootStarts.end());
	EXPECT_EQ(World->FindActorByName("OnlyStart"), Start);
	EXPECT_TRUE(World->TryStartPlay(AGameMode::StaticClass()));
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(Controller);
	auto* Pawn = Controller->GetPawn();
	ASSERT_TRUE(Pawn);
	EXPECT_EQ(Controller->GetLevel(), Root);
	EXPECT_EQ(Pawn->GetLevel(), Root);
	EXPECT_EQ(Pawn->GetActorTransform().Translation.x, 85.);
	ASSERT_TRUE(Start->SetActorLocation({90., 0., 0.}));
	ASSERT_TRUE(World->DestroyActor(Pawn));
	const auto Restart = World->GetGameMode()->RestartPlayer(Controller);
	ASSERT_TRUE(Restart) << Restart.error();
	ASSERT_TRUE(Controller->GetPawn());
	EXPECT_EQ(Controller->GetPawn()->GetLevel(), Root);
	EXPECT_EQ(Controller->GetPawn()->GetActorTransform().Translation.x, 90.);
	World->EndPlay();
	FWorldLevelTestAccess::Detach(*World, Child);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, EditorSelectionPreservesActiveLevelsAndChangesDefaultSpawnTarget)
{
	using namespace Durin;
	auto* World = CreateWorld(nullptr, EWorldType::Editor);
	auto* Root = World->GetPersistentLevel();
	auto* Camera = World->SpawnActor<ACameraActor>();
	ASSERT_NE(Camera, nullptr);
	auto* Child = NewObject<DLevel>(World, "EditingChild");
	EXPECT_FALSE(World->SetCurrentLevel(Child));
	FWorldLevelTestAccess::Attach(*World, Child);
	EXPECT_TRUE(World->TryStartPlay());
	const auto Timer = World->GetTimerManager().SetTimerForNextTick([] {});
	ASSERT_TRUE(World->GetTimerManager().IsTimerActive(Timer));
	EXPECT_TRUE(World->SetCurrentLevel(Child));
	EXPECT_FALSE(World->SetCurrentLevel(Child));
	EXPECT_FALSE(World->SetCurrentLevel(nullptr));
	EXPECT_EQ(World->GetCurrentLevel(), Child);
	EXPECT_EQ(World->GetPersistentLevel(), Root);
	EXPECT_EQ(World->GetLevels().size(), 2u);
	EXPECT_TRUE(Camera->GetCameraComponent()->IsRegistered());
	EXPECT_TRUE(World->GetTimerManager().IsTimerActive(Timer));
	auto* Placed = World->SpawnActor<AActor>();
	ASSERT_NE(Placed, nullptr);
	EXPECT_EQ(Placed->GetLevel(), Child);
	World->EndPlay();
	FWorldLevelTestAccess::Detach(*World, Child);
	EXPECT_EQ(World->GetCurrentLevel(), Root);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, SpawnSelectsExplicitThenOwnerThenPersistentLevel)
{
	using namespace Durin;
	auto* Host = CreateWorld();
	auto* Root = Host->GetPersistentLevel();
	auto* Child = NewObject<DLevel>(Host, "RoomInstance");
	FWorldLevelTestAccess::Attach(*Host, Child);
	ASSERT_EQ(Host->GetLevels().size(), 2u);
	EXPECT_EQ(Host->GetLevels().front().Get(), Root);

	auto* Owner = Child->SpawnActor<ACameraActor>("Camera");
	ASSERT_NE(Owner, nullptr);
	FActorSpawnParameters Params;
	Params.Name = "Shared";
	Params.NameMode = ESpawnActorNameMode::RequiredReturnNull;
	auto* PersistentActor = Host->SpawnActor<AActor>(Params);
	ASSERT_NE(PersistentActor, nullptr);
	EXPECT_EQ(PersistentActor->GetLevel(), Root);
	Params.Owner = Owner;
	auto* ChildActor = Host->SpawnActor(AActor::StaticClass(), Params);
	ASSERT_NE(ChildActor, nullptr);
	EXPECT_EQ(ChildActor->GetOuter(), Child);
	EXPECT_EQ(ChildActor->GetOwner(), Owner);
	EXPECT_TRUE(Child->ContainsActor(ChildActor));
	EXPECT_EQ(Host->SpawnActor<AActor>(Params), nullptr);
	Params.Name = "Reward";
	Params.OverrideLevel = Root;
	auto* Reward = Host->SpawnActor(AActor::StaticClass(), Params);
	ASSERT_NE(Reward, nullptr);
	EXPECT_EQ(Reward->GetLevel(), Root);
	EXPECT_EQ(Reward->GetOwner(), Owner);
	Params.Name = "Available";
	auto* Foreign = CreateWorld();
	Params.Owner = Foreign->SpawnActor<AActor>();
	ASSERT_NE(Params.Owner, nullptr);
	EXPECT_EQ(Host->SpawnActor<AActor>(Params), nullptr);
	Params.Owner = Owner;
	Params.OverrideLevel = Foreign->GetCurrentLevel();
	EXPECT_EQ(Host->SpawnActor<AActor>(Params), nullptr);
	ASSERT_TRUE(Child->DestroyActor(Owner));
	EXPECT_EQ(Reward->GetOwner(), nullptr);
	Params.OverrideLevel = Root;
	EXPECT_EQ(Host->SpawnActor<AActor>(Params), nullptr);
	Params.Owner = ChildActor;
	auto* Survivor = Host->SpawnActor<AActor>(Params);
	ASSERT_NE(Survivor, nullptr);
	EXPECT_EQ(Survivor->GetOwner(), ChildActor);
	Params.Name = "Rebound";
	auto TestClass = MakeNativeConstructionTestClass();
	FNativeConstructionTestActor::NextConstruction = [Host, Child] {
		FWorldLevelTestAccess::Detach(*Host, Child);
		FWorldLevelTestAccess::Attach(*Host, Child);
	};
	Params.Owner = nullptr;
	Params.OverrideLevel = Child;
	EXPECT_EQ(Host->SpawnActor(TestClass.get(), Params), nullptr);
	EXPECT_EQ(Child->FindActorByName(Params.Name), nullptr);
	EXPECT_EQ(Survivor->GetOwner(), ChildActor);
	FWorldLevelTestAccess::Detach(*Host, Child);
	Params.Owner = nullptr;
	Params.OverrideLevel = Child;
	EXPECT_EQ(Host->SpawnActor(AActor::StaticClass(), Params), nullptr);
	EXPECT_EQ(Child->SpawnActor<AActor>("Retired"), nullptr);
	EXPECT_EQ(Root->GetActors().size(), 3u);
	EXPECT_EQ(Child->GetActors().size(), 1u);
	Host->CleanupWorld();
	EXPECT_TRUE(Host->GetLevels().empty());
	MarkObjectHierarchyAsGarbage(Host);
	MarkObjectHierarchyAsGarbage(Foreign);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FLevelAssetTests, MapsRoundTripRepeatedStreamingPlacements)
{
	using namespace Durin;
	const auto Directory = Testing::GetTestWorkDirectory() / "StreamingMaps";
	Testing::RegisterMountPointForTests("/StreamingMaps/", Directory.generic_string() + "/");
	FPackagePath HostPath, ChildPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/StreamingMaps/Host", HostPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/StreamingMaps/Room", ChildPath));
	DWorld* Host = nullptr;
	DWorld* Room = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(HostPath, Host));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ChildPath, Room));
	ASSERT_NE(Host->GetPersistentLevel()->SpawnActor<ACameraActor>("Marker"), nullptr);
	ASSERT_NE(Room->GetPersistentLevel()->SpawnActor<APointLightActor>("Marker"), nullptr);
	auto* East = NewObject<DLevelStreaming>(Host, "East");
	EXPECT_TRUE(East->SetWorldAsset(TSoftObjectPtr<DWorld>(Room)));
	EXPECT_TRUE(East->SetInitialTarget(ELevelPlacementTarget::VisibleAtStartup));
	ASSERT_TRUE(Host->AddStreamingLevel(East));
	auto* West = NewObject<DLevelStreaming>(Host, "West");
	EXPECT_TRUE(West->SetWorldAsset(TSoftObjectPtr<DWorld>(Room)));
	FTransform WestTransform;
	WestTransform.Translation.x = 100.0;
	EXPECT_TRUE(West->SetLevelTransform(WestTransform));
	EXPECT_TRUE(West->SetInitialTarget(ELevelPlacementTarget::LoadedHidden));
	const auto WestId = West->GetInstanceId();
	const auto Duplicate = DuplicateObject(East, Host, "Duplicate");
	ASSERT_TRUE(Duplicate.has_value());
	EXPECT_FALSE(Host->AddStreamingLevel(*Duplicate));
	EXPECT_FALSE(West->SetWorldAsset(TSoftObjectPtr<DWorld>(Host)));
	EXPECT_FALSE(West->SetWorldAsset({}));
	EXPECT_FALSE(West->SetInitialTarget(static_cast<ELevelPlacementTarget>(255)));
	ASSERT_TRUE(Host->AddStreamingLevel(West));
	EXPECT_FALSE(Room->AddStreamingLevel(East));
	ASSERT_TRUE(SavePackage(Room->GetPackage()));
	ASSERT_TRUE(SavePackage(Host->GetPackage()));
	ASSERT_TRUE(UnloadPackage(HostPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(ChildPath));
	Host = LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(HostPath));
	ASSERT_NE(Host, nullptr);
	const auto& Entries = Host->GetStreamingLevels();
	ASSERT_EQ(Entries.size(), 2u);
	ASSERT_TRUE(Entries[0] && Entries[1]);
	EXPECT_EQ(Entries[0]->GetOuter(), Host);
	EXPECT_EQ(Entries[0]->GetInitialTarget(), ELevelPlacementTarget::VisibleAtStartup);
	EXPECT_EQ(Entries[1]->GetInitialTarget(), ELevelPlacementTarget::LoadedHidden);
	EXPECT_EQ(Entries[1]->GetInstanceId(), WestId);
	EXPECT_NE(Entries[0]->GetInstanceId(), WestId);
	EXPECT_EQ(Entries[1]->GetLevelTransform().Translation.x, 100.0);
	EXPECT_EQ(Entries[0]->GetWorldAsset().ToSoftObjectPath(), Testing::MakePackageLeafAssetObjectPathForTests(ChildPath));
	EXPECT_EQ(Entries[0]->GetWorldAsset(), Entries[1]->GetWorldAsset());
	EXPECT_EQ(Entries[1]->GetLoadedLevel(), nullptr);
	EXPECT_TRUE(Host->GetLevels().empty());
	EXPECT_EQ(FindResidentPackage(ChildPath), nullptr);
	EXPECT_NE(Cast<ACameraActor>(Host->GetPersistentLevel()->FindActorByName("Marker")), nullptr);
	Room = Entries[0]->GetWorldAsset().LoadSynchronous();
	ASSERT_NE(Room, nullptr);
	EXPECT_TRUE(Room->GetStreamingLevels().empty());
	EXPECT_NE(Cast<APointLightActor>(Room->GetPersistentLevel()->FindActorByName("Marker")), nullptr);
	EXPECT_TRUE(UnloadPackage(HostPath));
	EXPECT_TRUE(Testing::EnsurePackageNotResident(ChildPath));
}

TEST(FWorldTests, ReflectedClassNamesSeparateIdentityDisplayAndObjectDefaults)
{
	Durin::DClass* StaticMeshClass = Durin::AStaticMeshActor::StaticClass();
	EXPECT_EQ(StaticMeshClass->GetQualifiedName().ToString(), "Durin::AStaticMeshActor");
	EXPECT_EQ(StaticMeshClass->GetShortName(), "AStaticMeshActor");
	EXPECT_EQ(StaticMeshClass->GetDisplayName(), "Static Mesh Actor");
	EXPECT_EQ(StaticMeshClass->GetDefaultObjectName(), "StaticMeshActor");

	Durin::DClass* CameraClass = Durin::ACameraActor::StaticClass();
	EXPECT_EQ(CameraClass->GetDisplayName(), "Camera Actor");
	EXPECT_EQ(CameraClass->GetDefaultObjectName(), "CameraActor");

	Durin::DClass* ComponentClass = Durin::DSceneComponent::StaticClass();
	EXPECT_EQ(ComponentClass->GetDisplayName(), "Scene Component");
	EXPECT_EQ(ComponentClass->GetDefaultObjectName(), "SceneComponent");
}

TEST(FNativeConstructionTests, RecreatesComponentsWithImmediateOwnershipAndLiveLifecycle)
{
	auto* World = CreateWorld();
	auto TestClass = MakeNativeConstructionTestClass();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(World->SpawnActor(TestClass.get(), "Constructed"));
	ASSERT_NE(Actor, nullptr);
	const auto FirstKey = MakeGeneratedKey(1), SecondKey = MakeGeneratedKey(2);
	Actor->Desired = {{FirstKey, Durin::DSceneComponent::StaticClass()}, {SecondKey, Durin::DSceneComponent::StaticClass()}};
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	auto* First = Actor->Acquired[0]; auto* Second = Actor->Acquired[1];
	EXPECT_EQ(Actor->OwnedDuringConstruction, (std::vector<bool>{true, true}));
	EXPECT_TRUE(First->IsRegistered());
	EXPECT_EQ(static_cast<Durin::DSceneComponent*>(First)->GetAttachParent(), Actor->GetRootComponent());
	EXPECT_EQ(std::ranges::count_if(Actor->GetComponents(), [](const auto& Component) { return Component->GetCreationMethod() != Durin::EComponentCreationMethod::Generated; }), 1u);
	EXPECT_EQ(Actor->GetComponents().size(), 3u);
	EXPECT_EQ(First->GetCreationMethod(), Durin::EComponentCreationMethod::Generated);
	EXPECT_TRUE(First->HasAnyObjectFlags(Durin::EObjectFlags::Transient));
	EXPECT_FALSE(Actor->RenameComponent(First, "AuthoredName"));
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	EXPECT_NE(Actor->Acquired[0], First); EXPECT_NE(Actor->Acquired[1], Second);
	EXPECT_TRUE(First->IsPendingKill()); EXPECT_TRUE(Second->IsPendingKill());
	First = Actor->Acquired[0]; Second = Actor->Acquired[1];
	std::unordered_map<Durin::DObject*, Durin::DObject*> Duplicates;
	auto* Duplicate = static_cast<FNativeConstructionTestActor*>(Durin::DuplicateObject(
		Actor, World->GetCurrentLevel(), "DuplicateConstructed", &Duplicates).value());
	ASSERT_NE(Duplicate, nullptr);
	EXPECT_FALSE(Duplicates.contains(First)); EXPECT_FALSE(Duplicates.contains(Second));
	EXPECT_EQ(Duplicate->GetComponents().size(), 1u);
	Durin::MarkObjectHierarchyAsGarbage(Duplicate);
	Actor->Desired.resize(1);
	Actor->bAcquireFirstTwice = true;
	EXPECT_FALSE(Actor->RerunConstructionScripts());
	EXPECT_TRUE(First->IsPendingKill()); EXPECT_TRUE(Second->IsPendingKill());
	EXPECT_EQ(Actor->GetComponents().size(), 1u);
	EXPECT_EQ(Actor->FindGeneratedComponent(FirstKey), nullptr);
	Actor->bAcquireFirstTwice = false;
	Actor->Desired.front().second = Durin::DActorComponent::StaticClass();
	ASSERT_TRUE(Actor->RerunConstructionScripts()); // No preserved instance data: new class is allowed.
	EXPECT_EQ(Actor->FindGeneratedComponent(FirstKey)->GetClass(), Durin::DActorComponent::StaticClass());
	Actor->Desired.front().second = Durin::DSceneComponent::StaticClass();
	const auto Before = Actor->ConstructionCalls; Actor->bRequestAgain = true;
	ASSERT_TRUE(Actor->RerunConstructionScripts()); EXPECT_EQ(Actor->ConstructionCalls, Before + 2);
	First = Actor->Acquired[0]; Actor->bReconstructOnBeginPlay = true;
	EXPECT_TRUE(World->TryStartPlay());
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	EXPECT_TRUE(Actor->bOutputStableDuringBeginPlay);
	EXPECT_TRUE(First->IsPendingKill());
	First = Actor->Acquired[0]; EXPECT_TRUE(First->HasBegunPlay());
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	EXPECT_TRUE(First->IsPendingKill()); EXPECT_FALSE(First->HasBegunPlay());
	EXPECT_TRUE(Actor->Acquired[0]->HasBegunPlay());
	World->EndPlay(); EXPECT_FALSE(Actor->Acquired[0]->HasBegunPlay());
	Durin::MarkObjectHierarchyAsGarbage(World); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeConstructionTests, DefaultAddComponentApiMatchesByClassAndCreationOrder)
{
	auto* World = CreateWorld(); auto Class = MakeNativeConstructionTestClass();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(World->SpawnActor(Class.get(), "UnkeyedConstruction"));
	Actor->bUseAutomaticSourceKeys = true;
	Actor->Desired = {{MakeGeneratedKey(1), Durin::DSceneComponent::StaticClass()}, {MakeGeneratedKey(2), Durin::DSceneComponent::StaticClass()}};
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	auto* Old = static_cast<Durin::DSceneComponent*>(Actor->Acquired[0]);
	const auto OldName = Old->GetFName();
	Durin::FActorGeneratedComponentKey SourceKey; ASSERT_TRUE(Actor->GetGeneratedComponentKey(Old, SourceKey));
	Old->SetRelativeLocation({8.0, 0.0, 0.0});
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	auto* New = static_cast<Durin::DSceneComponent*>(Actor->Acquired[0]);
	EXPECT_NE(New, Old); EXPECT_EQ(New, Actor->FindGeneratedComponent(SourceKey));
	EXPECT_EQ(New->GetRelativeLocation(), Durin::FVector3(8.0, 0.0, 0.0));
	EXPECT_EQ(New->GetFName(), OldName); EXPECT_NE(Old->GetFName(), OldName);
	EXPECT_TRUE(Old->IsPendingKill());
	Actor->ConstructionLocation = Durin::FVector3(4.0, 0.0, 0.0);
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	EXPECT_FALSE(Actor->Acquired.front()->GetComponentInstanceData()); // Script-owned field is not an instance override.
	Actor->ConstructionLocation.reset();
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	EXPECT_EQ(static_cast<Durin::DSceneComponent*>(Actor->Acquired[0])->GetRelativeLocation(), Durin::FVector3(0.0));
	Durin::MarkObjectHierarchyAsGarbage(World); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeConstructionTests, InstanceCreationMethodRemainsPersistentAuthoredState)
{
	Durin::DWorld* World = CreateWorld();
	Durin::ACameraActor* Actor = World->SpawnActor<Durin::ACameraActor>();
	Durin::DActorComponent* Instance = Actor->AddInstanceComponent(
		Durin::DSceneComponent::StaticClass(), "Instance");
	ASSERT_NE(Instance, nullptr);
	EXPECT_EQ(Instance->GetCreationMethod(), Durin::EComponentCreationMethod::Instance);
	EXPECT_EQ(std::ranges::count_if(Actor->GetComponents(), [](const auto& Component) { return Component->GetCreationMethod() != Durin::EComponentCreationMethod::Generated; }), 2u);
	EXPECT_EQ(Actor->GetComponents().size(), 2u);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeConstructionTests, ReconstructionPreservesOwnerDirtyStateAndAllowsCrossPackageEdits)
{
	const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "NativeConstructionLevels";
	static std::unordered_set<std::filesystem::path> InitializedRoots;
	if (InitializedRoots.insert(Root).second)
	{
		Durin::Testing::RemoveTestWorkDirectory(Root);
		Durin::Testing::RegisterMountPointForTests(
			"/NativeConstructionTests/", Root.generic_string() + "/");
	}
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/NativeConstructionTests/Dirty", Path));
	Durin::DLevel* Level = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Level));
	auto TestClass = MakeNativeConstructionTestClass();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(Level->SpawnActor(
		TestClass.get(), "Constructed"));
	ASSERT_NE(Actor, nullptr);
	Actor->Desired = {{MakeGeneratedKey(1), Durin::DSceneComponent::StaticClass()}};
	Level->GetPackage()->ClearDirty();
	Durin::FPackagePath OtherPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/NativeConstructionTests/Other", OtherPath));
	Durin::DLevel* OtherLevel = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(OtherPath, OtherLevel));
	Actor->OtherActorToEdit = OtherLevel->SpawnActor<Durin::AActor>("Witness");
	ASSERT_NE(Actor->OtherActorToEdit, nullptr);
	OtherLevel->GetPackage()->ClearDirty();
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	EXPECT_TRUE(OtherLevel->GetPackage()->IsDirty());
	auto Transform = Actor->GetActorTransform();
	Transform.Translation.x += 1.0;
	ASSERT_TRUE(Actor->SetActorTransform(Transform));
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	Actor->OtherActorToEdit = Actor; // An explicit Modify in the callback can dirty the owner too.
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	EXPECT_TRUE(Level->GetPackage()->IsDirty());
	Actor->OtherActorToEdit = nullptr;
	Durin::MarkObjectHierarchyAsGarbage(OtherLevel->GetPackage());
	EXPECT_TRUE(Durin::UnloadPackage(Level->GetPackage(), Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FWorldTests, UsesReflectedDefaultNamesWhenNamesAreOmitted)
{
	Durin::DWorld* World = CreateWorld();
	Durin::ACameraActor* First = World->SpawnActor<Durin::ACameraActor>();
	Durin::ACameraActor* Second = World->SpawnActor<Durin::ACameraActor>();
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	EXPECT_EQ(First->GetName(), "CameraActor");
	EXPECT_EQ(Second->GetName(), "CameraActor_2");

	Durin::DActorComponent* Component = First->AddInstanceComponent(Durin::DSceneComponent::StaticClass());
	ASSERT_NE(Component, nullptr);
	EXPECT_EQ(Component->GetName(), "SceneComponent");
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, MakesDuplicateActorNamesUnique)
{
	Durin::DWorld* World = CreateWorld();
	Durin::ACameraActor* First = World->SpawnActor<Durin::ACameraActor>("Camera");
	Durin::ACameraActor* Second = World->SpawnActor<Durin::ACameraActor>("Camera");
	Durin::ACameraActor* Third = World->SpawnActor<Durin::ACameraActor>("Camera");

	EXPECT_EQ(First->GetName(), "Camera");
	EXPECT_EQ(Second->GetName(), "Camera_2");
	EXPECT_EQ(Third->GetName(), "Camera_3");

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, RenamesActorsWithUniqueNames)
{
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* First = World->SpawnActor<Durin::ACameraActor>("Camera");
	Durin::AActor* Second = World->SpawnActor<Durin::ACameraActor>("Other");
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	EXPECT_TRUE(World->GetCurrentLevel()->RenameActor(Second, "Camera"));
	EXPECT_EQ(Second->GetName(), "Camera_2");
	EXPECT_FALSE(World->GetCurrentLevel()->RenameActor(Second, Durin::FName()));
	EXPECT_EQ(Second->GetName(), "Camera_2");
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

#if DURIN_WITH_EDITOR

TEST(FWorldTests, DestroyAllActorsKeepsActorsSpawnedByRemovalCallbacks)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Level = World->GetCurrentLevel();
	const TObjectKey<AActor> First(World->SpawnActor<AActor>("First"));
	const TObjectKey<AActor> Last(World->SpawnActor<AActor>("Last"));
	ASSERT_TRUE(First.ResolveObjectPtr());
	ASSERT_TRUE(Last.ResolveObjectPtr());
	bool bHandled = false;
	const auto Handle = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda([&](DLevel& Changed, Durin::FActorHierarchyChange) {
		if (&Changed != Level || bHandled) return;
		bHandled = true;
		EXPECT_TRUE(World->DestroyActor(First.ResolveObjectPtr()));
		EXPECT_NE(World->SpawnActor<AActor>("Replacement"), nullptr);
	});
	Level->DestroyAllActors();
	FEditorSupportDelegates::ActorHierarchyChanged.Remove(Handle);
	EXPECT_TRUE(bHandled);
	EXPECT_EQ(First.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(Last.ResolveObjectPtr(), nullptr);
	EXPECT_NE(Level->FindActorByName("Replacement"), nullptr);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FWorldTests, NotifiesEditorWhenActorHierarchyChanges)
{
	Durin::DWorld* World = CreateWorld();
	Durin::DLevel* Level = World->GetCurrentLevel();
	Durin::Tests::FActorHierarchyChangeObserver Changes(*Level);

	Durin::AActor* Parent = World->SpawnActor<Durin::ACameraActor>("Parent");
	ASSERT_NE(Parent, nullptr);
	EXPECT_TRUE(Changes.Consume());

	Durin::AActor* Child = World->SpawnActor<Durin::ACameraActor>("Child");
	ASSERT_NE(Child, nullptr);
	EXPECT_TRUE(Changes.Consume());

	Child->SetActorHiddenInGame(true);
	EXPECT_FALSE(Changes.Consume());
	Durin::FTransform Transform;
	Transform.Translation = {1.0, 2.0, 3.0};
	EXPECT_TRUE(Child->SetActorTransform(Transform));
	EXPECT_FALSE(Changes.Consume());

	ASSERT_TRUE(Level->RenameActor(Child, "RenamedChild"));
	EXPECT_TRUE(Changes.Consume());
	EXPECT_FALSE(Level->RenameActor(Child, Durin::FName()));
	EXPECT_FALSE(Changes.Consume());

	ASSERT_TRUE(Child->GetRootComponent()->AttachToComponent(Parent->GetRootComponent()));
	EXPECT_TRUE(Changes.Consume());
	EXPECT_FALSE(Parent->AttachToActor(Child));
	EXPECT_FALSE(Changes.Consume());

	ASSERT_TRUE(Child->GetRootComponent()->DetachFromComponent());
	EXPECT_TRUE(Changes.Consume());

	ASSERT_TRUE(World->DestroyActor(Child));
	EXPECT_TRUE(Changes.Consume());

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
#endif

TEST(FWorldTests, TracksActorVisibility)
{
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	EXPECT_FALSE(Actor->IsHidden());
	Actor->SetActorHiddenInGame(true);
	EXPECT_TRUE(Actor->IsHidden());
	Actor->SetActorHiddenInGame(false);
	EXPECT_FALSE(Actor->IsHidden());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, RenamesComponentsWithUniqueNames)
{
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* Actor = World->SpawnActor<Durin::ACameraActor>("Camera");
	Durin::DActorComponent* First = Actor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Scene");
	Durin::DActorComponent* Second = Actor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Other");
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	EXPECT_TRUE(Actor->RenameComponent(Second, "Scene"));
	EXPECT_EQ(Second->GetName(), "Scene_2");
	EXPECT_FALSE(Actor->RenameComponent(Second, Durin::FName()));
	EXPECT_EQ(Second->GetName(), "Scene_2");
	EXPECT_FALSE(Actor->RenameComponent(nullptr, "Invalid"));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, DistinguishesExactAndPolymorphicComponentQueries)
{
	Durin::DWorld* World = CreateWorld();
	Durin::ACameraActor* Camera = World->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Camera, nullptr);
	Durin::DCameraComponent* CameraComponent = Camera->GetCameraComponent();
	ASSERT_NE(CameraComponent, nullptr);

	EXPECT_EQ(Camera->FindComponentByExactClass<Durin::DCameraComponent>(), CameraComponent);
	EXPECT_EQ(Camera->FindComponentByExactClass<Durin::DSceneComponent>(), nullptr);
	EXPECT_EQ(Camera->FindComponentByClass<Durin::DSceneComponent>(), CameraComponent);

	const std::vector<Durin::DSceneComponent*> SceneComponents = Camera->FindComponentsByClass<Durin::DSceneComponent>();
	ASSERT_EQ(SceneComponents.size(), 1);
	EXPECT_EQ(SceneComponents.front(), CameraComponent);
	std::vector<Durin::DSceneComponent*> Output = {nullptr};
	const Durin::AActor* ConstCamera = Camera;
	ConstCamera->GetComponents(Output);
	ASSERT_EQ(Output.size(), 1u);
	EXPECT_EQ(Output.front(), CameraComponent);
	EXPECT_EQ(ConstCamera->FindComponentByClass<Durin::DSceneComponent>(), CameraComponent);
	const size_t ComponentCount = Camera->GetComponents().size();
	Camera->AddOwnedComponent(CameraComponent);
	EXPECT_EQ(Camera->GetComponents().size(), ComponentCount);
	EXPECT_EQ(CameraComponent->GetOwner<Durin::AActor>(), Camera);
	EXPECT_EQ(CameraComponent->GetOwner<Durin::ACameraActor>(), Camera);

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FWorldTests, SpawnsActorsAndComponentsFromRuntimeClasses)
{
	Durin::DWorld* World = CreateWorld();
	Durin::AActor* First = World->SpawnActor(Durin::ACameraActor::StaticClass(), "RuntimeCamera");
	Durin::AActor* Second = World->SpawnActor(Durin::ACameraActor::StaticClass(), "RuntimeCamera");
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	EXPECT_TRUE(First->IsA<Durin::ACameraActor>());
	EXPECT_EQ(Second->GetName(), "RuntimeCamera_2");
	EXPECT_EQ(World->SpawnActor(Durin::DSceneComponent::StaticClass(), "InvalidActor"), nullptr);

	Durin::DActorComponent* Instance = First->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "ExtraScene");
	ASSERT_NE(Instance, nullptr);
	EXPECT_TRUE(First->IsInstanceComponent(Instance));
	EXPECT_EQ(Instance->GetOwner(), First);
	EXPECT_EQ(Instance->GetOuter(), First);
	EXPECT_TRUE(Instance->IsRegistered());
	auto* SceneInstance = static_cast<Durin::DSceneComponent*>(Instance);
	EXPECT_EQ(SceneInstance->GetAttachParent(), First->GetRootComponent());
	EXPECT_EQ(First->AddInstanceComponent(Durin::ACameraActor::StaticClass(), "InvalidComponent"), nullptr);
	EXPECT_FALSE(First->DestroyInstanceComponent(static_cast<Durin::ACameraActor*>(First)->GetCameraComponent()));

	const Durin::FObjectKey InstanceKey(Instance);
	EXPECT_TRUE(First->DestroyInstanceComponent(Instance));
	EXPECT_EQ(Durin::GDObjectArray.Resolve(InstanceKey), Instance);
	EXPECT_EQ(InstanceKey.ResolveObjectPtr(), nullptr);
	EXPECT_FALSE(Durin::IsValid(Instance));
	EXPECT_TRUE(Instance->IsPendingKill());
	EXPECT_FALSE(Instance->IsRegistered());
	EXPECT_FALSE(First->IsInstanceComponent(Instance));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(InstanceKey), nullptr);
}

TEST(FWorldTests, RuntimeClassConstructionRejectsInvalidClassMetadata)
{
	auto ConstructActor = [](const Durin::FObjectInitializer& Initializer) { new (Initializer.GetObj()) Durin::AActor(Initializer); };
	Durin::DClass AbstractActor(
		Durin::EC_StaticConstructor, "AbstractActor", sizeof(Durin::AActor), alignof(Durin::AActor), Durin::EObjectFlags::Transient,
		Durin::EClassFlags::Abstract, Durin::EClassCastFlags::DClass, ConstructActor
	);
	AbstractActor.SetSuperStructBase(Durin::AActor::StaticClass());
	EXPECT_FALSE(Durin::CanConstructObjectOfClass(&AbstractActor, Durin::AActor::StaticClass()));

	Durin::DClass MissingConstructor(
		Durin::EC_StaticConstructor, "MissingConstructor", sizeof(Durin::AActor), alignof(Durin::AActor), Durin::EObjectFlags::Transient,
		Durin::EClassFlags::None, Durin::EClassCastFlags::DClass, nullptr
	);
	MissingConstructor.SetSuperStructBase(Durin::AActor::StaticClass());
	EXPECT_FALSE(Durin::CanConstructObjectOfClass(&MissingConstructor, Durin::AActor::StaticClass()));
	EXPECT_FALSE(Durin::CanConstructObjectOfClass(Durin::DSceneComponent::StaticClass(), Durin::AActor::StaticClass()));

	const std::vector<Durin::DClass*> ActorClasses = Durin::GetDerivedClasses(Durin::AActor::StaticClass(), true);
	EXPECT_NE(std::ranges::find(ActorClasses, Durin::ACameraActor::StaticClass()), ActorClasses.end());
	EXPECT_NE(std::ranges::find(ActorClasses, Durin::AStaticMeshActor::StaticClass()), ActorClasses.end());
	EXPECT_TRUE(std::ranges::is_sorted(ActorClasses, [](const Durin::DClass* Left, const Durin::DClass* Right) {
		return Left->GetQualifiedName().ToString() < Right->GetQualifiedName().ToString();
	}));
}

TEST(FWorldTests, OnlyExplicitCamerasAutoActivate)
{
	Durin::DWorld* World = CreateWorld();
	auto* First = static_cast<Durin::ACameraActor*>(World->SpawnActor(Durin::ACameraActor::StaticClass(), "First"));
	auto* Second = static_cast<Durin::ACameraActor*>(World->SpawnActor(Durin::ACameraActor::StaticClass(), "Second"));
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	EXPECT_EQ(Durin::ACameraActor::FindAutoActivateCamera(*World), nullptr);
	Second->bAutoActivateForPlayer = true;
	EXPECT_TRUE(World->DestroyActor(First));
	EXPECT_EQ(Durin::ACameraActor::FindAutoActivateCamera(*World), Second);
	EXPECT_TRUE(World->DestroyActor(Second));
	EXPECT_EQ(Durin::ACameraActor::FindAutoActivateCamera(*World), nullptr);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FLevelAssetTests, PostProcessSettingsAndVolumeBoundsSurviveReopen)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Root = Testing::GetTestWorkDirectory() / "PostProcessMaps";
	Testing::RegisterMountPointForTests("/PostProcessMaps/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/PostProcessMaps/Volumes", Path));
	DWorld* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, World));
	auto* Level = World->GetPersistentLevel();
	auto* Local = Level->SpawnActor<APostProcessVolume>("Local");
	auto* Global = Level->SpawnActor<APostProcessVolume>("Global");
	auto* Camera = Level->SpawnActor<ACameraActor>("Camera");
	ASSERT_TRUE(Local && Global && Camera);
	Local->SetPriority(3.f);
	Local->BlendRadius = 12.;
	ASSERT_TRUE(Local->GetBox()->SetBoxHalfExtent({2., 3., 4.}));
	Local->GetBox()->SetWorldLocation({40., 5., 6.});
	Local->Settings.bOverride_ExposureEV = true;
	Local->Settings.ExposureEV = 2.f;
	Global->SetUnbound(true);
	Global->bEnabled = false;
	Global->Settings.ExposureEV = -2.f;
	Camera->GetCameraComponent()->PostProcessBlendWeight = .25f;
	const auto LocalId = Local->GetActorGuid();
	const auto GlobalId = Global->GetActorGuid();
	ASSERT_TRUE(SavePackage(World->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	World = LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(World);
	Level = World->GetPersistentLevel();
	Local = Cast<APostProcessVolume>(Level->FindActorByName("Local"));
	Global = Cast<APostProcessVolume>(Level->FindActorByName("Global"));
	Camera = Cast<ACameraActor>(Level->FindActorByName("Camera"));
	ASSERT_TRUE(Local && Global && Camera);
	EXPECT_EQ(Local->GetActorGuid(), LocalId);
	EXPECT_EQ(Global->GetActorGuid(), GlobalId);
	EXPECT_EQ(Local->GetProperties().Priority, 3.f);
	EXPECT_EQ(Local->BlendRadius, 12.);
	ASSERT_EQ(Local->GetRootComponent(), Local->GetBox());
	EXPECT_EQ(Local->GetBox()->GetBoxHalfExtent(), FVector3(2., 3., 4.));
	EXPECT_EQ(Local->GetBox()->GetWorldLocation(), FVector3(40., 5., 6.));
	EXPECT_TRUE(Local->Settings.bOverride_ExposureEV);
	EXPECT_EQ(Local->Settings.ExposureEV, 2.f);
	EXPECT_TRUE(Global->IsUnbound());
	EXPECT_FALSE(Global->bEnabled);
	EXPECT_FALSE(Global->Settings.bOverride_ExposureEV);
	EXPECT_EQ(Global->Settings.ExposureEV, -2.f);
	EXPECT_EQ(Camera->GetCameraComponent()->PostProcessBlendWeight, .25f);
	EXPECT_TRUE(UnloadPackage(Path));
}

TEST(FWorldTests, PartitionRejectsGridOutsideTheRuntimeHash)
{
	using namespace Durin;
	TStrongObjectPtr<DWorld> World(CreateWorld(nullptr, EWorldType::PIE));
	auto* Partition = World->CreateWorldPartition();
	ASSERT_EQ(Partition, World->CreateWorldPartition());
	auto* Grid = Partition->GetRuntimePartition();
	ASSERT_TRUE(Grid);
	ASSERT_TRUE(World->ValidateLoadedObjectGraph({}));
	ASSERT_TRUE(Grid->Rename("MovedLayer", Partition));
	EXPECT_FALSE(World->ValidateLoadedObjectGraph({}));
	ASSERT_TRUE(Grid->Rename("MainLayer", Partition->GetRuntimeHash()));
	ASSERT_TRUE(World->ValidateLoadedObjectGraph({}));

	World->UpdateLevelStreaming();
	EXPECT_FALSE(GDObjectArray.FindObjectWithOuter(Partition, "StreamingPolicy"));
	World->CleanupWorld();
}

TEST(FLevelAssetTests, RestoresMissingActorGuidsAndPersistsPartitionIdentity)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Root = Testing::GetTestWorkDirectory() / "ActorGuids";
	Testing::RegisterMountPointForTests("/ActorGuids/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ActorGuids/Legacy", Path));
	DWorld* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, World));
	auto* Level = World->GetPersistentLevel();
	auto* Spatial = Level->SpawnActor<AActor>("Spatial");
	auto* Unpartitioned = Level->SpawnActor<AActor>("Unpartitioned");
	ASSERT_TRUE(Spatial && Unpartitioned);
	ASSERT_TRUE(Spatial->GetActorGuid().IsValid());
	ASSERT_TRUE(Unpartitioned->GetActorGuid().IsValid());
	EXPECT_NE(Spatial->GetActorGuid(), Unpartitioned->GetActorGuid());

	const FGuid SpatialId = Spatial->GetActorGuid();
	auto* Partition = World->CreateWorldPartition();
	EXPECT_TRUE(Spatial->GetIsSpatiallyLoaded());
	Unpartitioned->SetIsSpatiallyLoaded(false);
	auto* Grid = Cast<DRuntimePartitionGrid>(Partition->GetRuntimePartition());
	ASSERT_TRUE(Grid);
	Grid->CellSize = 23.;
	Grid->GridOrigin = {12., -3., 25.};
	Grid->bIs2D = false;
	Grid->LoadingRange = 51.;
	const auto* GuidProperty = AActor::StaticClass()->FindPropertyByName("ActorGuid");
	ASSERT_NE(GuidProperty, nullptr);
	// Older packages omitted the field. Its default value is an invalid GUID.
	*static_cast<FGuid*>(GuidProperty->GetValuePtr(Unpartitioned)) = {};
	ASSERT_TRUE(SavePackage(World->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));

	const auto ObjectPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	World = LoadObject<DWorld>(ObjectPath);
	ASSERT_NE(World, nullptr);
	Level = World->GetPersistentLevel();
	Spatial = Level->FindActorByName("Spatial");
	Unpartitioned = Level->FindActorByName("Unpartitioned");
	ASSERT_TRUE(Spatial && Unpartitioned);
	EXPECT_EQ(Spatial->GetActorGuid(), SpatialId);
	const FGuid UnpartitionedId = Unpartitioned->GetActorGuid();
	ASSERT_TRUE(UnpartitionedId.IsValid());
	EXPECT_NE(UnpartitionedId, SpatialId);
	ASSERT_TRUE(Level->RenameActor(Unpartitioned, "Renamed"));

	const auto Copy = DuplicateObject(World, GetTransientPackage(), "ActorGuidMapCopy");
	ASSERT_TRUE(Copy.has_value());
	const auto* Copied = (*Copy)->GetPersistentLevel()->FindActorByName("Spatial");
	ASSERT_TRUE(Copied && Copied->GetIsSpatiallyLoaded());
	EXPECT_TRUE(Copied->GetActorGuid().IsValid());
	EXPECT_NE(Copied->GetActorGuid(), SpatialId);
	MarkObjectHierarchyAsGarbage(*Copy);

	ASSERT_TRUE(SavePackage(World->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	World = LoadObject<DWorld>(ObjectPath);
	ASSERT_NE(World, nullptr);
	Partition = World->GetWorldPartition();
	ASSERT_TRUE(Partition && Cast<DWorldPartitionRuntimeHashSet>(Partition->GetRuntimeHash()));
	EXPECT_EQ(Partition->GetRuntimeHash()->GetOuter(), Partition);
	Grid = Cast<DRuntimePartitionGrid>(Partition->GetRuntimePartition());
	ASSERT_TRUE(Grid);
	EXPECT_EQ(Grid->GetOuter(), Partition->GetRuntimeHash());
	EXPECT_EQ(Grid->CellSize, 23.);
	EXPECT_EQ(Grid->GridOrigin, FVector3(12., -3., 25.));
	EXPECT_FALSE(Grid->bIs2D);
	EXPECT_EQ(Grid->LoadingRange, 51.);
	Spatial = World->GetPersistentLevel()->FindActorByName("Spatial");
	ASSERT_TRUE(Spatial && Spatial->GetIsSpatiallyLoaded());
	EXPECT_EQ(Spatial->GetActorGuid(), SpatialId);
	const auto* Renamed = World->GetPersistentLevel()->FindActorByName("Renamed");
	ASSERT_NE(Renamed, nullptr);
	EXPECT_EQ(Renamed->GetActorGuid(), UnpartitionedId);
	EXPECT_FALSE(Renamed->GetIsSpatiallyLoaded());
	EXPECT_TRUE(UnloadPackage(Path));
}

TEST(FLevelAssetTests, SavesLoadsTransformsAttachmentsCameraAndDefaultComponents)
{
	const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "Levels";
	static std::unordered_set<std::filesystem::path> InitializedRoots;
	if (InitializedRoots.insert(Root).second)
	{
		Durin::Testing::RemoveTestWorkDirectory(Root);
		Durin::Testing::RegisterMountPointForTests("/LevelTests/", Root.generic_string() + "/");
	}

	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/LevelTests/TransformRoundTrip", Path));
	Durin::DWorld* Map = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(Path, Map));
	auto* Level = Map->GetPersistentLevel();
	Durin::ACameraActor* ParentActor = Level->SpawnActor<Durin::ACameraActor>("ParentCamera");
	Durin::ACameraActor* ChildActor = Level->SpawnActor<Durin::ACameraActor>("ChildCamera");
	Durin::DActorComponent* ExtraComponent = ChildActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "ExtraScene");
	ASSERT_NE(ExtraComponent, nullptr);
	auto* OrderedComponent = ChildActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "OrderedExtra");
	ASSERT_NE(OrderedComponent, nullptr);
	ASSERT_TRUE(ChildActor->SetInstanceComponentPresence(OrderedComponent, false));
	ASSERT_TRUE(ChildActor->SetInstanceComponentPresence(OrderedComponent, true, true, 0));
	ASSERT_TRUE(static_cast<Durin::DSceneComponent*>(OrderedComponent)->AttachToComponent(ChildActor->GetRootComponent(), Durin::EAttachmentTransformRule::KeepRelative));
	ASSERT_TRUE(ParentActor->SetActorLabel("Camera display label"));
	ParentActor->bAutoActivateForPlayer = true;

	Durin::FTransform ParentTransform;
	ParentTransform.Translation = {10.0, 20.0, 30.0};
	ParentTransform.Scale3D = {2.0, 2.0, 2.0};
	ParentActor->SetActorTransform(ParentTransform);
	ASSERT_TRUE(ChildActor->AttachToActor(ParentActor, Durin::EAttachmentTransformRule::KeepRelative));
	Durin::FTransform ChildRelative;
	ChildRelative.Translation = {1.0, 2.0, 3.0};
	ChildActor->GetRootComponent()->SetRelativeTransform(ChildRelative);
	ParentActor->GetCameraComponent()->SetFieldOfViewDegrees(75.0f);
	ParentActor->GetCameraComponent()->SetNearClip(0.25f);
	ParentActor->GetCameraComponent()->SetFarClip(2500.0f);
	ParentActor->GetCameraComponent()->SetAspectRatio(Durin::ECameraAspectRatioMode::Custom, 2.39f);

	ASSERT_TRUE(Durin::SavePackage(Level->GetPackage()));
	ASSERT_FALSE(Level->GetPackage()->IsDirty());
	ASSERT_TRUE(Durin::UnloadPackage(Path));

	auto* World = Durin::LoadObject<Durin::DWorld>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
	ASSERT_NE(World, nullptr);
	auto* Loaded = World->GetPersistentLevel();
	ASSERT_NE(Loaded, nullptr);
	EXPECT_EQ(Loaded->GetActors().size(), 2u);
	auto* LoadedParent = dynamic_cast<Durin::ACameraActor*>(Loaded->FindActorByName("ParentCamera"));
	auto* LoadedChild = dynamic_cast<Durin::ACameraActor*>(Loaded->FindActorByName("ChildCamera"));
	ASSERT_NE(LoadedParent, nullptr);
	EXPECT_EQ(LoadedParent->GetActorLabel(), "Camera display label");
	ASSERT_NE(LoadedChild, nullptr);
	EXPECT_EQ(LoadedChild->GetActorLabel(), "ChildCamera");
	EXPECT_TRUE(LoadedParent->bAutoActivateForPlayer);
	EXPECT_FALSE(LoadedChild->bAutoActivateForPlayer);
	EXPECT_EQ(LoadedParent->GetComponents().size(), 1u);
	ASSERT_EQ(LoadedChild->GetComponents().size(), 3u);
	ASSERT_EQ(LoadedChild->GetInstanceComponents().size(), 2u);
	EXPECT_EQ(LoadedChild->GetInstanceComponents().front()->GetFName(), Durin::FName("OrderedExtra"));
	EXPECT_EQ(LoadedChild->GetComponents()[1], LoadedChild->GetInstanceComponents()[0]);
	EXPECT_EQ(LoadedChild->GetComponents()[2], LoadedChild->GetInstanceComponents()[1]);
	auto* LoadedExtraComponent = dynamic_cast<Durin::DSceneComponent*>(LoadedChild->GetInstanceComponents().back().Get());
	ASSERT_NE(LoadedExtraComponent, nullptr);
	EXPECT_EQ(LoadedExtraComponent->GetCreationMethod(), Durin::EComponentCreationMethod::Instance);
	EXPECT_EQ(LoadedChild->GetRootComponent()->GetCreationMethod(),
		Durin::EComponentCreationMethod::Native);
	EXPECT_EQ(LoadedExtraComponent->GetAttachParent(), LoadedChild->GetRootComponent());
	ExpectVectorNear(LoadedParent->GetActorTransform().Translation, ParentTransform.Translation);
	ExpectVectorNear(LoadedChild->GetRootComponent()->GetRelativeTransform().Translation, ChildRelative.Translation);
	EXPECT_EQ(LoadedChild->GetAttachParentActor(), LoadedParent);
	EXPECT_NEAR(LoadedParent->GetCameraComponent()->GetFieldOfViewDegrees(), 75.0f, 1.e-6f);
	EXPECT_NEAR(LoadedParent->GetCameraComponent()->GetNearClip(), 0.25f, 1.e-6f);
	EXPECT_NEAR(LoadedParent->GetCameraComponent()->GetFarClip(), 2500.0f, 1.e-6f);
	EXPECT_EQ(LoadedParent->GetCameraComponent()->GetAspectRatioMode(), Durin::ECameraAspectRatioMode::Custom);
	EXPECT_NEAR(LoadedParent->GetCameraComponent()->GetCustomAspectRatio(), 2.39f, 1.e-6f);

	World->InitWorld();
	EXPECT_EQ(World->GetActors().size(), 2u);
	EXPECT_EQ(Loaded->GetWorld(), World);
	World->CleanupWorld();
	EXPECT_EQ(Loaded->GetWorld(), nullptr);
	EXPECT_TRUE(Durin::UnloadPackage(Path));
}

TEST(FWorldTests, BuiltInActorsOwnTheirDefaultComponents)
{
	Durin::DWorld* World = CreateWorld();
	Durin::ACameraActor* Camera = World->SpawnActor<Durin::ACameraActor>("Camera");
	Durin::AStaticMeshActor* Mesh = World->SpawnActor<Durin::AStaticMeshActor>("Mesh");
	Durin::ADirectionalLightActor* Light = World->SpawnActor<Durin::ADirectionalLightActor>("Light");
	Durin::DCameraComponent* CameraComponent = Camera->GetCameraComponent();
	Durin::DStaticMeshComponent* MeshComponent = Mesh->GetStaticMeshComponent();
	Durin::DDirectionalLightComponent* LightComponent = Light->GetLightComponent();

	ASSERT_EQ(Camera->GetComponents().size(), 1u);
	EXPECT_EQ(Camera->GetComponents().front().Get(), CameraComponent);
	EXPECT_EQ(Camera->FindComponentByClass<Durin::DCameraComponent>(), CameraComponent);
	EXPECT_EQ(Camera->GetRootComponent(), CameraComponent);
	EXPECT_EQ(CameraComponent->GetOwner(), Camera);
	EXPECT_EQ(CameraComponent->GetOuter(), Camera);

	ASSERT_EQ(Mesh->GetComponents().size(), 1u);
	EXPECT_EQ(Mesh->GetComponents().front().Get(), MeshComponent);
	EXPECT_EQ(Mesh->FindComponentByClass<Durin::DStaticMeshComponent>(), MeshComponent);
	EXPECT_EQ(Mesh->GetRootComponent(), MeshComponent);
	EXPECT_EQ(MeshComponent->GetOwner(), Mesh);
	EXPECT_EQ(MeshComponent->GetOuter(), Mesh);

	ASSERT_EQ(Light->GetComponents().size(), 1u);
	EXPECT_EQ(Light->GetComponents().front().Get(), LightComponent);
	EXPECT_EQ(Light->FindComponentByClass<Durin::DDirectionalLightComponent>(), LightComponent);
	EXPECT_EQ(Light->GetRootComponent(), LightComponent);
	EXPECT_EQ(LightComponent->GetOwner(), Light);

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeConstructionTests, SceneOverridesUseSharedCacheAndConstructionAuthoredPoseWins)
{
	auto TestClass = MakeNativeConstructionTestClass();
	auto* World = CreateWorld();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(World->SpawnActor(TestClass.get(), "InstanceOverrideActor"));
	ASSERT_NE(Actor, nullptr);
	Actor->Desired = {{MakeGeneratedKey(201), Durin::DSceneComponent::StaticClass()}};
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	auto* Scene = Durin::Cast<Durin::DSceneComponent>(Actor->Acquired.front()); ASSERT_NE(Scene, nullptr);
	EXPECT_FALSE(Scene->GetComponentInstanceData());
	Scene->SetRelativeLocation({9.0, 0.0, 0.0});
	ASSERT_TRUE(Scene->GetComponentInstanceData());
	ASSERT_TRUE(Actor->RerunConstructionScripts()); Scene = static_cast<Durin::DSceneComponent*>(Actor->Acquired.front()); EXPECT_EQ(Scene->GetRelativeLocation(), Durin::FVector3(9.0, 0.0, 0.0));
	// The fresh component already has this pose when construction writes it.
	Actor->ConstructionLocation = Durin::FVector3(0.0);
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	Scene = static_cast<Durin::DSceneComponent*>(Actor->Acquired.front());
	EXPECT_EQ(Scene->GetRelativeLocation(), *Actor->ConstructionLocation);
	EXPECT_TRUE(Scene->IsTransformModifiedByConstructionScript());
	Durin::MarkObjectHierarchyAsGarbage(World); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeConstructionTests, InstanceSourceUsesExactIdentityOwnerKeyAndClass)
{
	auto TestClass = MakeNativeConstructionTestClass();
	auto* World = CreateWorld();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(World->SpawnActor(TestClass.get(), "InstanceSourceActor"));
	ASSERT_NE(Actor, nullptr);
	Actor->Desired = {{MakeGeneratedKey(202), Durin::DSceneComponent::StaticClass()}};
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	auto* Scene = Actor->Acquired.front();
	Durin::FActorComponentInstanceSourceInfo Source(Scene);
	EXPECT_TRUE(Source.MatchesComponent(*Scene));
	const auto WrongKey = MakeGeneratedKey(203); EXPECT_FALSE(Source.MatchesComponent(*Scene, &WrongKey));
	Durin::TStrongObjectPtr<Durin::DSceneComponent> Impostor(Durin::NewObject<Durin::DSceneComponent>(Actor, "SameNamedImpostor"));
	EXPECT_FALSE(Source.MatchesComponent(*Impostor));
	Durin::FComponentInstanceDataCache DefaultCache(*Actor);
	static_cast<Durin::DSceneComponent*>(Scene)->SetRelativeLocation({3.0, 0.0, 0.0});
	Durin::FComponentInstanceDataCache Cache(*Actor);
	Durin::TStrongObjectPtr<Durin::AActor> Other(Durin::NewObject<Durin::AActor>());
	EXPECT_FALSE(Cache.Validate(Other.Get()));
	Durin::FActorRootComponentReconstructionData WrongRoot(*Other);
	EXPECT_FALSE(WrongRoot.Validate(Actor));
	const auto RetiredKey = MakeGeneratedKey(202);
	for (auto* IncompatibleClass : {Durin::DActorComponent::StaticClass(), Durin::DSplineComponent::StaticClass()})
	{
		Actor->ConstructionLocation = Durin::FVector3(4.0, 0.0, 0.0);
		Actor->Desired = {{RetiredKey, IncompatibleClass}};
		EXPECT_FALSE(Actor->RerunConstructionScripts());
		EXPECT_EQ(Actor->FindGeneratedComponent(RetiredKey), nullptr);
		EXPECT_FALSE(DefaultCache.ValidateComponent(*Scene, &RetiredKey));
		Actor->ConstructionLocation.reset();
		Actor->Desired = {{RetiredKey, Durin::DSceneComponent::StaticClass()}};
		ASSERT_TRUE(Actor->RerunConstructionScripts());
		Scene = Actor->Acquired.front();
		static_cast<Durin::DSceneComponent*>(Scene)->SetRelativeLocation({3.0, 0.0, 0.0});
	}
	// Release the child before collecting the actor whose test class is scoped here.
	Impostor.Reset();
	Durin::MarkObjectHierarchyAsGarbage(World); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeConstructionTests, SharedSuspensionCoalescesOrdinaryInputChanges)
{
	auto* World = CreateWorld(); auto Class = MakeNativeConstructionTestClass();
	auto* Actor = static_cast<FNativeConstructionTestActor*>(World->SpawnActor(Class.get(), "SuspendedConstruction"));
	const auto Before = Actor->ConstructionCalls;
	{
		Durin::FScopedSuspendRerunConstructionScripts Outer(*Actor);
		Actor->Desired = {{MakeGeneratedKey(401), Durin::DSceneComponent::StaticClass()}};
		ASSERT_TRUE(Actor->RerunConstructionScripts());
		{
			Durin::FScopedSuspendRerunConstructionScripts Nested(*Actor);
			Actor->Desired.push_back({MakeGeneratedKey(402), Durin::DSceneComponent::StaticClass()});
			ASSERT_TRUE(Actor->RerunConstructionScripts());
		}
		EXPECT_EQ(Actor->ConstructionCalls, Before);
	}
	EXPECT_EQ(Actor->ConstructionCalls, Before + 1); EXPECT_EQ(Actor->Acquired.size(), 2u);
	Durin::MarkObjectHierarchyAsGarbage(World); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeConstructionTests, ResetOwnedComponentsUsesNativeGraphAndExcludesAbsentInstances)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* Actor = World->SpawnActor<ACameraActor>(); ASSERT_NE(Actor, nullptr);
	TStrongObjectPtr<DSceneComponent> Native(NewObject<DSceneComponent>(Actor, "NativeInner"));
	TStrongObjectPtr<DActorComponent> Instance(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "AbsentInstance"));
	ASSERT_TRUE(Instance); ASSERT_TRUE(Actor->SetInstanceComponentPresence(Instance.Get(), false));
	Actor->RemoveOwnedComponent(Native.Get()); EXPECT_FALSE(Actor->OwnsComponent(Native.Get()));
	Actor->ResetOwnedComponents();
	EXPECT_TRUE(Actor->OwnsComponent(Native.Get())); EXPECT_FALSE(Actor->OwnsComponent(Instance.Get()));
	const auto Components = Actor->GetComponentsSnapshot(); Actor->ResetOwnedComponents();
	EXPECT_EQ(Actor->GetComponentsSnapshot(), Components);
	EXPECT_EQ(Actor->GetComponents().size(), 2u);
	Instance.Reset();
	Native.Reset();
	MarkObjectHierarchyAsGarbage(World); CollectGarbage(Durin::EObjectFlags::Standalone);
}
