#include "NativeAssetRuntimeTestSupport.h"
#include "Misc/UnifiedError.h"
#include "NativeAssetBuildTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "../StaticMeshTestAccess.h"
#include "World/WorldServiceTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Load.h"
#include "Actors/CameraActor.h"
#include "Actors/StaticMeshActor.h"
#include "Collision/CollisionGeometry.h"
#include "Components/ShapeComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/Class.h"
#include "DObject/Archive.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "DObject/Package.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Math/Operations.h"
#include "Modules/ModuleManager.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "Physics/BodySetup.h"
#include "Physics/PhysicsScene.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "Threading/TaskRuntime.h"

#include <gtest/gtest.h>

namespace
{
#if defined(_WIN32)
	inline constexpr uint64 ExpectedPrimitiveRetainedBytes =
		DURIN_BUILD_DEBUG ? 224u : 216u;
	inline constexpr uint64 ExpectedCompoundRetainedBytes =
		DURIN_BUILD_DEBUG ? 8'288u : 8'280u;
#else
	inline constexpr uint64 ExpectedPrimitiveRetainedBytes = 216u;
	inline constexpr uint64 ExpectedCompoundRetainedBytes = 8'280u;
#endif
	auto MakeBoxBody(
		const Durin::FVector3& Center,
		const Durin::FVector3& HalfExtent = Durin::FVector3(0.5),
		const Durin::FQuat& Rotation = Durin::FQuatConstants::Identity) -> Durin::FPhysicsBodyDesc
	{
		Durin::FPhysicsBodyDesc Desc;
		Desc.SimpleGeometry = Durin::FCollisionGeometryRef::MakePrimitive(
			Durin::FCollisionShape::MakeBox(HalfExtent));
		Desc.SimpleTransform = Durin::FTransform();
		Desc.SimpleTransform.Translation = Center;
		Desc.SimpleTransform.Rotation = Rotation;
		return Desc;
	}

	auto CreatePhysicsWorld() -> Durin::DWorld*
	{
		Durin::Testing::InitializeAssetSystemForTests();
		RegisterWorldServicesForTests();
		auto* World = Durin::NewObject<Durin::DWorld>();
		EXPECT_NO_THROW(World->InitializeSubsystems());
		EXPECT_TRUE(World->SetCurrentLevel(Durin::NewObject<Durin::DLevel>(World, "PhysicsLevel")));
		return World;
	}

	auto AddWorldBox(
		Durin::DWorld& World,
		Durin::FVector3 Center,
		Durin::FVector3 HalfExtent) -> Durin::DBoxComponent*
	{
		auto* Actor = World.SpawnActor<Durin::ACameraActor>("BoxOwner");
		auto* Box = Durin::Cast<Durin::DBoxComponent>(
			Actor->AddInstanceComponent(Durin::DBoxComponent::StaticClass(), "Collision"));
		EXPECT_NE(Box, nullptr);
		EXPECT_TRUE(Box->SetBoxHalfExtent(HalfExtent));
		EXPECT_TRUE(Box->SetCollisionProfileName(Durin::CollisionProfile::WorldStatic));
		Box->SetWorldLocation(Center);
		return Box;
	}
}

TEST(FPrimitiveComponentCollisionEditingTests, DirectFilterEditsLeaveThePreviousProfile)
{
	Durin::Testing::InitializeAssetSystemForTests();
	auto* Actor = Durin::NewObject<Durin::ACameraActor>();
	auto* Component = Durin::Cast<Durin::DBoxComponent>(
		Actor->AddInstanceComponent(Durin::DBoxComponent::StaticClass(), "Collision"));
	ASSERT_NE(Component, nullptr);
	Durin::FProperty* BodyProperty = Component->GetClass()->FindPropertyByName("BodyInstance");
	ASSERT_NE(BodyProperty, nullptr);
	auto* BodyStructProperty = static_cast<Durin::FStructProperty*>(BodyProperty);
	Durin::FProperty* EnabledProperty = BodyStructProperty->GetStruct()->FindPropertyByName(
		Durin::FName("CollisionEnabled"));
	ASSERT_NE(EnabledProperty, nullptr);
	auto* Body = BodyProperty->ContainerPtrToValuePtr<Durin::FBodyInstance>(Component);
	ASSERT_NE(Body, nullptr);
	ASSERT_EQ(Body->CollisionProfileName, Durin::CollisionProfile::NoCollision);

	Body->CollisionEnabled = Durin::ECollisionEnabled::QueryOnly;
	const std::array Path{
		Durin::FPropertyPathSegment{BodyProperty},
		Durin::FPropertyPathSegment{EnabledProperty}
	};
	Component->PostEditChangeProperty({
		BodyProperty, EnabledProperty, Path, Durin::EPropertyChangeType::ValueSet, Durin::EPropertyChangeOrigin::Edit
	});

	EXPECT_EQ(Component->GetCollisionEnabled(), Durin::ECollisionEnabled::QueryOnly);
	EXPECT_TRUE(Component->GetCollisionProfileName().IsNone());
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPrimitiveComponentCollisionEditingTests, RepeatedCustomFilterValuesKeepPackageClean)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/CollisionFilter/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CollisionFilter/Edits", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Box = NewObject<DBoxComponent>(Package, "Box");
	ASSERT_NE(Box, nullptr);
	ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::WorldStatic));
	Package->ClearDirty();
	Box->SetCollisionObjectType(Box->GetCollisionObjectType());
	EXPECT_TRUE(Box->GetCollisionProfileName().IsNone());
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	Box->SetCollisionObjectType(Box->GetCollisionObjectType());
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::WorldStatic));
	Package->ClearDirty();
	Box->SetCollisionResponseToChannel(ECollisionChannel::Visibility, ECollisionResponse::Block);
	EXPECT_TRUE(Box->GetCollisionProfileName().IsNone());
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	Box->SetCollisionResponseToChannel(ECollisionChannel::Visibility, ECollisionResponse::Ignore);
	EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty();
	Box->SetCollisionResponseToChannel(ECollisionChannel::Visibility, ECollisionResponse::Ignore);
	EXPECT_FALSE(Package->IsDirty());
	MarkObjectHierarchyAsGarbage(Package);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPrimitiveComponentCollisionEditingTests, RestoringSettingsDoesNotConvertPresetsToCustom)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Box = NewObject<DBoxComponent>();
	auto* Property = Box->GetClass()->FindPropertyByName("BodyInstance");
	ASSERT_NE(Property, nullptr);
	auto* Enabled = static_cast<FStructProperty*>(Property)->GetStruct()->FindPropertyByName("CollisionEnabled");
	ASSERT_NE(Enabled, nullptr);
	for (const auto Origin : {EPropertyChangeOrigin::Undo, EPropertyChangeOrigin::Redo})
	{
		ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::Trigger));
		Box->PostEditChangeProperty({Property, Enabled, {}, EPropertyChangeType::ValueSet, Origin});
		EXPECT_EQ(Box->GetCollisionProfileName(), CollisionProfile::Trigger);
	}
	Box->PostEditChangeProperty({Property, Property, {}, EPropertyChangeType::ValueSet});
	EXPECT_EQ(Box->GetCollisionProfileName(), CollisionProfile::Trigger);
	MarkObjectHierarchyAsGarbage(Box);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPrimitiveComponentCollisionEditingTests, ObjectCompletionReconcilesRestoredCollisionWithoutAFieldNotification)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Box = AddWorldBox(*World, FVector3(0.0), FVector3(1.0));
	ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::BlockAll));
	ASSERT_EQ(World->GetPhysicsScene().GetBodyCount(), 1u);
	auto* Body = Box->GetClass()->FindPropertyByName("BodyInstance")->ContainerPtrToValuePtr<FBodyInstance>(Box);
	for (auto Profile : {CollisionProfile::NoCollision, CollisionProfile::BlockAll})
	{
		Box->PreEditUndo();
		Body->CollisionProfileName = Profile;
		ASSERT_TRUE(Body->LoadProfileData());
		Box->PostEditUndo();
		const bool bEnabled = Profile == CollisionProfile::BlockAll;
		EXPECT_EQ(World->GetPhysicsScene().GetBodyCount(), bEnabled ? 1u : 0u);
		FHitResult Hit;
		EXPECT_EQ(World->LineTraceSingleByChannel(Hit, FVector3(-2.0, 0.0, 0.0),
			FVector3(2.0, 0.0, 0.0), ECollisionChannel::Visibility), bEnabled);
	}
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPrimitiveComponentCollisionEditingTests, CollisionArchivesPreserveCustomResponsesAndQueryBehavior)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Box = AddWorldBox(*World, FVector3(0.0), FVector3(1.0));
	auto* Property = Box->GetClass()->FindPropertyByName("BodyInstance");
	ASSERT_NE(Property, nullptr);
	auto* Body = Property->ContainerPtrToValuePtr<FBodyInstance>(Box);
	for (const auto Purpose : {EArchivePurpose::PropertySnapshot, EArchivePurpose::Duplicate,
		EArchivePurpose::AuthoredPackage, EArchivePurpose::CookedPackage})
	{
		ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::BlockAll));
		Box->SetCollisionResponseToChannel(ECollisionChannel::Visibility, ECollisionResponse::Ignore);
		Box->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Overlap);
		FByteBuffer Bytes;
		FObjectMemoryWriter Writer(Bytes, Purpose);
		SerializeReflectedPropertyValue(Writer, *Property, Box);
		ASSERT_FALSE(Writer.IsError());
		ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::NoCollision));
		FObjectMemoryReader Reader(Bytes, Purpose);
		SerializeReflectedPropertyValue(Reader, *Property, Box);
		ASSERT_FALSE(Reader.IsError());
		EXPECT_TRUE(Box->GetCollisionProfileName().IsNone());
		EXPECT_EQ(Body->CollisionResponses.GetResponse(ECollisionChannel::Visibility), ECollisionResponse::Ignore);
		EXPECT_EQ(Body->CollisionResponses.GetResponse(ECollisionChannel::Camera), ECollisionResponse::Overlap);
		EXPECT_EQ(Body->CollisionResponses.GetResponse(ECollisionChannel::Pawn), ECollisionResponse::Block);
		Box->RecreatePhysicsState();
		FHitResult Hit;
		EXPECT_FALSE(World->LineTraceSingleByChannel(Hit, FVector3(-2.0, 0.0, 0.0),
			FVector3(2.0, 0.0, 0.0), ECollisionChannel::Visibility));
		EXPECT_FALSE(World->LineTraceSingleByChannel(Hit, FVector3(-2.0, 0.0, 0.0),
			FVector3(2.0, 0.0, 0.0), ECollisionChannel::Camera));
		EXPECT_TRUE(World->LineTraceSingleByChannel(Hit, FVector3(-2.0, 0.0, 0.0),
			FVector3(2.0, 0.0, 0.0), ECollisionChannel::Pawn));
	}
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPrimitiveComponentCollisionEditingTests, SparseResponsesTrackOnlyCustomChannelDifferences)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Box = NewObject<DBoxComponent>();
	auto* Property = Box->GetClass()->FindPropertyByName("BodyInstance");
	ASSERT_NE(Property, nullptr);
	const auto& Responses = Property->ContainerPtrToValuePtr<FBodyInstance>(Box)->CollisionResponses;
	ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::BlockAll));
	Box->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Ignore);
	ASSERT_EQ(Responses.GetResponseArray().size(), 1u);
	EXPECT_EQ(Responses.GetResponseArray()[0].Channel, FName("Camera"));
	EXPECT_EQ(Responses.GetResponseArray()[0].Response, ECollisionResponse::Ignore);
	Box->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Block);
	EXPECT_TRUE(Responses.GetResponseArray().empty());

	ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::Trigger));
	EXPECT_TRUE(Responses.GetResponseArray().empty());
	Box->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Block);
	EXPECT_EQ(Responses.GetResponseArray().size(), MaximumPhysicsChannels - 1);
	EXPECT_EQ(Box->GetCollisionResponseToChannel(ECollisionChannel::Visibility), ECollisionResponse::Overlap);
	EXPECT_EQ(Box->GetCollisionResponseToChannel(static_cast<ECollisionChannel>(31)), ECollisionResponse::Overlap);
	MarkObjectHierarchyAsGarbage(Box);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPrimitiveComponentCollisionEditingTests, ProfileArchivesResolvePresetAndRejectUnknownNames)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Box = NewObject<DBoxComponent>();
	auto* Property = Box->GetClass()->FindPropertyByName("BodyInstance");
	ASSERT_NE(Property, nullptr);
	auto* Body = Property->ContainerPtrToValuePtr<FBodyInstance>(Box);
	for (const FName Name : {CollisionProfile::Trigger, FName("MissingProfile")})
	{
		Body->CollisionProfileName = Name;
		Body->CollisionResponses.SetCollisionResponseContainer(FCollisionResponseContainer(ECollisionResponse::Block));
		FByteBuffer Bytes;
		FObjectMemoryWriter Writer(Bytes, EArchivePurpose::PropertySnapshot);
		SerializeReflectedPropertyValue(Writer, *Property, Box);
		ASSERT_FALSE(Writer.IsError());
		FObjectMemoryReader Reader(Bytes, EArchivePurpose::PropertySnapshot);
		SerializeReflectedPropertyValue(Reader, *Property, Box);
		EXPECT_EQ(Reader.IsError(), Name != CollisionProfile::Trigger);
		if (Name == CollisionProfile::Trigger)
		{
			EXPECT_EQ(Body->CollisionEnabled, ECollisionEnabled::QueryOnly);
			for (const auto Response : Body->CollisionResponses.GetResponseContainer().Responses)
				EXPECT_EQ(Response, ECollisionResponse::Overlap);
		}
		else
		{
			const auto* Validation = std::get_if<FObjectValidationError>(&Reader.GetValueFailureCause());
			ASSERT_NE(Validation, nullptr);
			EXPECT_EQ(Validation->Code, EObjectValidationError::StructRejected);
			EXPECT_FALSE(Validation->StructName.empty());
			const auto Cause = std::dynamic_pointer_cast<const FBodyInstanceValidationCause>(Validation->Cause);
			ASSERT_TRUE(Cause);
			EXPECT_EQ(Cause->CollisionProfileName, "MissingProfile");
			for (const auto Response : Body->CollisionResponses.GetResponseContainer().Responses) EXPECT_EQ(Response, ECollisionResponse::Block);
			Body->CollisionProfileName = NAME_None;
			EXPECT_EQ(Cause->CollisionProfileName, "MissingProfile");
		}
	}
	MarkObjectHierarchyAsGarbage(Box);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPrimitiveComponentCollisionEditingTests, LevelPackageAndDuplicatePreserveCollisionSettings)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	const auto Root = Testing::GetTestWorkDirectory() / "CollisionPersistence";
	Testing::RegisterMountPointForTests("/CollisionPersistence/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CollisionPersistence/Level", Path));
	DLevel* Level = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Level));
	auto* Actor = Level->SpawnActor<ACameraActor>("CollisionOwner");
	ASSERT_NE(Actor, nullptr);
	for (const FName Name : {FName("Trigger"), FName("Custom")})
	{
		auto* Box = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), Name));
		ASSERT_NE(Box, nullptr);
		ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::Trigger));
		if (Name == FName("Custom"))
		{
			Box->SetCollisionResponseToChannel(ECollisionChannel::Visibility, ECollisionResponse::Ignore);
			Box->SetCollisionResponseToChannel(ECollisionChannel::Pawn, ECollisionResponse::Block);
		}
	}
	ASSERT_TRUE(SavePackage(Level->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	DLevel* Loaded = nullptr;
	{
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DLevel>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Loaded, nullptr);
	auto* Copy = DuplicateObject(Loaded, Durin::GetTransientPackage(), "CollisionCopy").value();
	ASSERT_NE(Copy, nullptr);
	for (auto* Current : {Loaded, Copy})
	{
		auto* Owner = Current->FindActorByName("CollisionOwner");
		ASSERT_NE(Owner, nullptr);
		uint32 BoxCount = 0;
		for (const auto& Entry : Owner->GetComponents())
		{
			auto* Box = Cast<DBoxComponent>(Entry);
			if (!Box) continue;
			++BoxCount;
			auto* Property = Box->GetClass()->FindPropertyByName("BodyInstance");
			ASSERT_NE(Property, nullptr);
			const auto* Body = Property->ContainerPtrToValuePtr<FBodyInstance>(Box);
			const bool bCustom = Box->GetCollisionProfileName().IsNone();
			EXPECT_EQ(bCustom, Box->GetFName() == FName("Custom"));
			EXPECT_EQ(Body->CollisionEnabled, ECollisionEnabled::QueryOnly);
			EXPECT_EQ(Body->CollisionResponses.GetResponse(ECollisionChannel::Visibility),
				bCustom ? ECollisionResponse::Ignore : ECollisionResponse::Overlap);
			EXPECT_EQ(Body->CollisionResponses.GetResponse(ECollisionChannel::Pawn),
				bCustom ? ECollisionResponse::Block : ECollisionResponse::Overlap);
			EXPECT_EQ(Body->CollisionResponses.GetResponse(ECollisionChannel::Camera), ECollisionResponse::Overlap);
		}
		EXPECT_EQ(BoxCount, 2u);
	}
	MarkObjectHierarchyAsGarbage(Copy);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
}

TEST(FPhysicsPublicContractTests, FreezesCompleteNamesAndReflectionIdentities)
{
	static_assert(std::same_as<decltype(std::declval<Durin::DWorld&>().GetPhysicsScene()), Durin::FPhysicsScene&>);
	static_assert(requires(Durin::DWorld& World, Durin::FHitResult& Hit) {
		World.LineTraceSingleByChannel(Hit, Durin::FVector3(0.0), Durin::FVector3(1.0), Durin::ECollisionChannel::Visibility);
	});
	Durin::Testing::InitializeAssetSystemForTests();
	EXPECT_EQ(Durin::DBodySetup::StaticClass()->GetQualifiedName().ToString(), "Durin::DBodySetup");
	EXPECT_EQ(Durin::DShapeComponent::StaticClass()->GetQualifiedName().ToString(), "Durin::DShapeComponent");
	EXPECT_EQ(Durin::DBoxComponent::StaticClass()->GetQualifiedName().ToString(), "Durin::DBoxComponent");
	EXPECT_EQ(Durin::DCapsuleComponent::StaticClass()->GetQualifiedName().ToString(), "Durin::DCapsuleComponent");
	EXPECT_NE(Durin::DPrimitiveComponent::StaticClass()->FindPropertyByName("BodyInstance"), nullptr);
	EXPECT_NE(Durin::DCapsuleComponent::StaticClass()->FindPropertyByName("CapsuleRadius"), nullptr);
	EXPECT_NE(Durin::DCapsuleComponent::StaticClass()->FindPropertyByName("CapsuleHalfHeight"), nullptr);
	EXPECT_EQ(Durin::DBodySetup::StaticClass()->FindPropertyByName("Dimensions"), nullptr);
	Durin::FProperty* Dimensions = Durin::FSimpleCollisionElement::StaticStruct()->FindPropertyByName("Dimensions");
	ASSERT_NE(Dimensions, nullptr);
	EXPECT_EQ(Dimensions->GetTypedMetadata().Category, "Shape");
	EXPECT_EQ(Dimensions->GetTypedMetadata().Units, Durin::EPropertyUnit::Meters);
}

TEST(FPhysicsGeometryTests, RaycastsRotatedPositiveScaleBoxes)
{
	Durin::FPhysicsScene Scene;
	Durin::FPhysicsBodyDesc Body = MakeBoxBody(
		{0.0, 0.0, 0.0}, {1.0, 0.5, 0.5},
		Durin::Math::MakeQuaternionFromAxisAngleDegrees(45.0, Durin::FVectorConstants::Up));
	Body.SimpleTransform.Scale3D = {2.0, 1.0, 1.0};
	ASSERT_TRUE(Scene.AddBody(Body).IsValid());
	Durin::FPhysicsQueryHit Hit;
	ASSERT_TRUE(Scene.LineTraceSingle({-4.0, 0.0, 0.0}, {4.0, 0.0, 0.0}, {}, Hit));
	EXPECT_GT(Hit.Time, 0.0);
	EXPECT_LT(Hit.Time, 0.5);
	EXPECT_NEAR(Durin::Math::Length(Hit.ImpactNormal), 1.0, 1.e-8);
}

TEST(FPhysicsGeometryTests, SweepsCapsulesAndReportsInitialPenetration)
{
	Durin::FPhysicsScene Scene;
	ASSERT_TRUE(Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}, {0.5, 3.0, 3.0})).IsValid());
	Durin::FTransform CapsuleTransform;
	CapsuleTransform.Translation = {-3.0, 0.0, 0.0};
	const Durin::FCollisionShape Capsule = Durin::FCollisionShape::MakeCapsule(0.4, 1.0);
	Durin::FPhysicsQueryHit Hit;
	ASSERT_TRUE(Scene.SweepSingle(Capsule, CapsuleTransform, {6.0, 0.0, 0.0}, {}, Hit));
	EXPECT_NEAR(Hit.Time, 0.35, 2.e-3);
	EXPECT_LT(Hit.ImpactNormal.x, -0.99);
	CapsuleTransform.Translation = {0.0, 0.0, 0.0};
	ASSERT_TRUE(Scene.SweepSingle(Capsule, CapsuleTransform, {1.0, 0.0, 0.0}, {}, Hit));
	EXPECT_TRUE(Hit.bStartPenetrating);
	EXPECT_DOUBLE_EQ(Hit.Time, 0.0);
	EXPECT_GE(Hit.PenetrationDepth, 0.0);
}

TEST(FPhysicsSceneTests, AppliesTwoSidedFiltersIgnoresAndStableTieBreaking)
{
	Durin::FPhysicsScene Scene;
	Durin::FPhysicsBodyDesc First = MakeBoxBody({0.0, 0.0, 0.0});
	Durin::FPhysicsBodyDesc Second = First;
	const Durin::FPhysicsActorHandle FirstHandle = Scene.AddBody(First);
	const Durin::FPhysicsActorHandle SecondHandle = Scene.AddBody(Second);
	ASSERT_TRUE(FirstHandle.IsValid());
	ASSERT_TRUE(SecondHandle.IsValid());
	Durin::FPhysicsQueryHit Hit;
	ASSERT_TRUE(Scene.LineTraceSingle({-2.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, {}, Hit));
	EXPECT_EQ(Hit.ActorHandle, FirstHandle);
	Durin::FPhysicsQueryFilter Ignored;
	Ignored.IgnoredActors.push_back(FirstHandle);
	ASSERT_TRUE(Scene.LineTraceSingle({-2.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, Ignored, Hit));
	EXPECT_EQ(Hit.ActorHandle, SecondHandle);
	Second.Filter.Responses[0] = Durin::EPhysicsQueryResponse::Ignore;
	ASSERT_TRUE(Scene.UpdateBody(SecondHandle, Second));
	EXPECT_FALSE(Scene.LineTraceSingle({-2.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, Ignored, Hit));
	EXPECT_TRUE(Scene.RemoveBody(SecondHandle));
	EXPECT_FALSE(Scene.RemoveBody(SecondHandle));
}

TEST(FPhysicsSceneTests, RejectsOffThreadAndNonFiniteInputWithoutMutation)
{
	Durin::FPhysicsScene Scene;
	const Durin::FPhysicsActorHandle Handle = Scene.AddBody(MakeBoxBody({0.0, 0.0, 0.0}));
	ASSERT_TRUE(Handle.IsValid());
	bool bRemoved = true;
	bool bQueried = true;
	std::thread Worker([&] {
		Durin::FPhysicsQueryHit Hit;
		bRemoved = Scene.RemoveBody(Handle);
		bQueried = Scene.LineTraceSingle({-1.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {}, Hit);
	});
	Worker.join();
	EXPECT_FALSE(bRemoved);
	EXPECT_FALSE(bQueried);
	EXPECT_TRUE(Scene.ContainsBody(Handle));
	Durin::FPhysicsQueryHit Hit;
	EXPECT_FALSE(Scene.LineTraceSingle(
		{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}, {1.0, 0.0, 0.0}, {}, Hit));
	EXPECT_TRUE(Scene.ContainsBody(Handle));
}

TEST(FPhysicsWorldTests, SynchronizesComponentLifecycleTransformAndWorldIsolation)
{
	Durin::DWorld* World = CreatePhysicsWorld();
	Durin::DWorld* OtherWorld = CreatePhysicsWorld();
	Durin::DBoxComponent* Box = AddWorldBox(*World, {0.0, 0.0, 0.0}, {1.0, 1.0, 1.0});
	ASSERT_EQ(World->GetPhysicsScene().GetBodyCount(), 1u);
	EXPECT_EQ(OtherWorld->GetPhysicsScene().GetBodyCount(), 0u);
	Durin::FHitResult Hit;
	ASSERT_TRUE(World->LineTraceSingleByChannel(
		Hit, {-3.0, 0.0, 0.0}, {3.0, 0.0, 0.0}, Durin::ECollisionChannel::Visibility));
	EXPECT_EQ(Hit.Component, Box);
	Box->SetWorldLocation({10.0, 0.0, 0.0});
	EXPECT_FALSE(World->LineTraceSingleByChannel(
		Hit, {-3.0, 0.0, 0.0}, {3.0, 0.0, 0.0}, Durin::ECollisionChannel::Visibility));
	Box->UnregisterComponent();
	EXPECT_EQ(World->GetPhysicsScene().GetBodyCount(), 0u);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::MarkObjectHierarchyAsGarbage(OtherWorld);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, IgnoredComponentHandlesAreScopedToTheQueriedWorld)
{
	Durin::DWorld* World = CreatePhysicsWorld();
	Durin::DWorld* OtherWorld = CreatePhysicsWorld();
	auto* LocalBox = AddWorldBox(*World, {0.0, 0.0, 0.0}, {1.0, 1.0, 1.0});
	auto* ForeignBox = AddWorldBox(*OtherWorld, {0.0, 0.0, 0.0}, {1.0, 1.0, 1.0});
	ASSERT_TRUE(LocalBox->GetPhysicsActorHandle().IsValid());
	ASSERT_EQ(LocalBox->GetPhysicsActorHandle(), ForeignBox->GetPhysicsActorHandle());

	Durin::FCollisionQueryParams Params;
	Params.AddIgnoredComponent(ForeignBox);
	Params.AddIgnoredActor(ForeignBox->GetOwner());
	const auto Channel = Durin::ECollisionChannel::Visibility;
	const auto Shape = Durin::FCollisionShape::MakeSphere(0.5);
	Durin::FTransform Start;
	Start.Translation = {-3.0, 0.0, 0.0};
	Durin::FHitResult Hit;
	std::vector<Durin::FOverlapResult> Overlaps;
	EXPECT_TRUE(World->LineTraceSingleByChannel(Hit, Start.Translation, {3.0, 0.0, 0.0}, Channel, Params));
	EXPECT_EQ(Hit.Component, LocalBox);
	EXPECT_TRUE(World->SweepSingleByChannel(Hit, Shape, Start, {6.0, 0.0, 0.0}, Channel, Params));
	EXPECT_EQ(Hit.Component, LocalBox);
	EXPECT_TRUE(World->OverlapMultiByChannel(Overlaps, Shape, {}, Channel, Params));
	ASSERT_EQ(Overlaps.size(), 1u);
	EXPECT_EQ(Overlaps.front().Component, LocalBox);

	Params.AddIgnoredComponent(LocalBox);
	EXPECT_FALSE(World->LineTraceSingleByChannel(Hit, Start.Translation, {3.0, 0.0, 0.0}, Channel, Params));
	EXPECT_FALSE(World->SweepSingleByChannel(Hit, Shape, Start, {6.0, 0.0, 0.0}, Channel, Params));
	EXPECT_FALSE(World->OverlapMultiByChannel(Overlaps, Shape, {}, Channel, Params));
	EXPECT_TRUE(Overlaps.empty());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::MarkObjectHierarchyAsGarbage(OtherWorld);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, SourceObjectAndComponentIgnoresMatchIndependentPublishedIDs)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Target = AddWorldBox(*World, {}, FVector3(1));
	auto* Source = AddWorldBox(*World, {10, 0, 0}, FVector3(1));
	FCollisionQueryParams IgnoreOwner, IgnoreSource, IgnoreSourceComponent, IgnoreTargetAsSource, IgnoreTarget;
	IgnoreOwner.AddIgnoredActor(Target->GetOwner());
	IgnoreSource.AddIgnoredSourceObject(Source);
	IgnoreSourceComponent.AddIgnoredComponent(Source);
	IgnoreTargetAsSource.AddIgnoredSourceObject(Target);
	IgnoreTarget.AddIgnoredComponent(Target);

	auto Check = [&](const FCollisionQueryParams& Params, bool bExpectedHit) {
		FHitResult Hit;
		std::vector<FOverlapResult> Overlaps;
		const auto Sphere = FCollisionShape::MakeSphere(0.25);
		const auto Channel = ECollisionChannel::Visibility;
		FTransform Start;
		Start.Translation = {-3, 0, 0};
		EXPECT_EQ(World->LineTraceSingleByChannel(Hit, Start.Translation, {3, 0, 0}, Channel, Params), bExpectedHit);
		EXPECT_EQ(Hit.Component, bExpectedHit ? Target : nullptr);
		EXPECT_EQ(Hit.Actor, bExpectedHit ? Target->GetOwner() : nullptr);
		EXPECT_EQ(World->SweepSingleByChannel(Hit, Sphere, Start, {6, 0, 0}, Channel, Params), bExpectedHit);
		EXPECT_EQ(World->OverlapMultiByChannel(Overlaps, Sphere, {}, Channel, Params), bExpectedHit);
		EXPECT_EQ(Overlaps.size(), bExpectedHit ? 1u : 0u);
	};

	Check(IgnoreOwner, false);
	Check(IgnoreSource, true);
	const auto Handle = Target->GetPhysicsActorHandle();
	Target->SetPhysicsSourceObject(Source);
	EXPECT_EQ(Target->GetPhysicsActorHandle(), Handle);
	Check(IgnoreSource, false);
	Check(IgnoreOwner, true);
	Check(IgnoreSourceComponent, true);
	Check(IgnoreTargetAsSource, true);
	Check(IgnoreTarget, false);

	Target->UnregisterComponent();
	Target->RegisterComponent();
	Check(IgnoreSource, false);
	Target->SetPhysicsSourceObject(Source->GetOwner());
	FCollisionQueryParams IgnoreSourceActor;
	IgnoreSourceActor.AddIgnoredActor(Source->GetOwner());
	Check(IgnoreSourceActor, false);
	Check(IgnoreSource, true);
	Target->SetPhysicsSourceObject(nullptr);
	Check(IgnoreOwner, false);
	Check(IgnoreSourceActor, true);

	// A saved ignore list remains safe when the source dies. Republishing uses the live owner.
	Target->SetPhysicsSourceObject(Source);
	Source->DestroyComponent();
	Target->RecreatePhysicsState();
	Check(IgnoreSource, true);
	Check(IgnoreOwner, false);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, FiltersActorAndComponentBeforeNarrowPhaseInOneSubmission)
{
	using namespace Durin;
	DWorld* World = CreatePhysicsWorld();
	auto* IgnoredBox = AddWorldBox(*World, {}, FVector3(1.0));
	auto* TargetActor = World->SpawnActor<ACameraActor>("TargetOwner");
	auto AddBox = [](AActor* Owner, const char* Name) {
		auto* Box = Cast<DBoxComponent>(Owner->AddInstanceComponent(DBoxComponent::StaticClass(), Name));
		EXPECT_TRUE(Box->SetBoxHalfExtent(FVector3(1.0)));
		EXPECT_TRUE(Box->SetCollisionProfileName(CollisionProfile::WorldStatic));
		return Box;
	};
	auto* IgnoredComponent = AddBox(TargetActor, "IgnoredComponent");
	FCollisionQueryParams Params;
	Params.AddIgnoredActor(IgnoredBox->GetOwner());
	Params.AddIgnoredComponent(IgnoredComponent);
	// A saved filter follows the actor's new components and an existing component's new body.
	AddBox(IgnoredBox->GetOwner(), "AddedAfterIgnore");
	const auto PreviousHandle = IgnoredComponent->GetPhysicsActorHandle();
	IgnoredComponent->UnregisterComponent();
	IgnoredComponent->RegisterComponent();
	ASSERT_NE(IgnoredComponent->GetPhysicsActorHandle(), PreviousHandle);
	auto* Target = AddBox(TargetActor, "Target");
	Target->SetWorldLocation({4.0, 0.0, 0.0});

	FTransform Start;
	Start.Translation = {-4.0, 0.0, 0.0};
	const FVector3 Delta{12.0, 0.0, 0.0};
	const auto Sphere = FCollisionShape::MakeSphere(0.25);
	auto& Scene = World->GetPhysicsScene();
	for (const auto Policy : {EPhysicsSceneQueryExecutionPolicy::Reference, EPhysicsSceneQueryExecutionPolicy::Production})
	{
		ASSERT_TRUE(Scene.SetQueryExecutionPolicy(Policy));
		ASSERT_TRUE(Scene.ResetQueryDiagnostics());
		FHitResult Hit;
		const auto Channel = ECollisionChannel::Visibility;
		ASSERT_TRUE(World->LineTraceSingleByChannel(Hit, Start.Translation, Start.Translation + Delta, Channel, Params));
		EXPECT_EQ(Hit.Component, Target);
		ASSERT_TRUE(World->SweepSingleByChannel(Hit, Sphere, Start, Delta, Channel, Params));
		EXPECT_EQ(Hit.Component, Target);
		std::vector<FOverlapResult> Hits;
		ASSERT_TRUE(World->OverlapMultiByChannel(Hits, FCollisionShape::MakeSphere(8.0), {}, Channel, Params));
		ASSERT_EQ(Hits.size(), 1u);
		EXPECT_EQ(Hits.front().Component, Target);
		for (const auto& Counters : Scene.CaptureQueryDiagnostics().Queries)
		{
			EXPECT_EQ(Counters.SubmittedQueries, 1u);
			EXPECT_EQ(Counters.IgnoredBodies, 3u);
			EXPECT_EQ(Counters.NarrowPhasePairTests, 1u);
		}
	}
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, FilterEditsKeepTheBodyAndImmediatelyChangeTraceResults)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Wall = AddWorldBox(*World, {}, FVector3(1));
	const auto Handle = Wall->GetPhysicsActorHandle();
	ASSERT_TRUE(Handle.IsValid());
	auto& Scene = World->GetPhysicsScene();
	const auto Before = Scene.CaptureQueryDiagnostics().Mutations;
	FCollisionResponseParams Params;
	Params.CollisionResponse.SetResponse(ECollisionChannel::Pawn, ECollisionResponse::Ignore);
	auto HitsWall = [&] {
		FHitResult Hit;
		return World->LineTraceSingleByChannel(Hit, {-3, 0, 0}, {3, 0, 0}, ECollisionChannel::Camera, {}, Params)
			&& Hit.Component == Wall;
	};
	EXPECT_TRUE(HitsWall());
	Wall->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Ignore);
	EXPECT_FALSE(HitsWall());
	Wall->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Block);
	EXPECT_TRUE(HitsWall());
	Wall->SetCollisionObjectType(ECollisionChannel::Pawn);
	EXPECT_FALSE(HitsWall());
	ASSERT_TRUE(Wall->SetCollisionProfileName(CollisionProfile::WorldStatic));
	EXPECT_TRUE(HitsWall());
	EXPECT_EQ(Wall->GetPhysicsActorHandle(), Handle);
	EXPECT_EQ(Scene.GetBodyCount(), 1u);
	const auto After = Scene.CaptureQueryDiagnostics().Mutations;
	EXPECT_EQ(After.FilterOnlyUpdates - Before.FilterOnlyUpdates, 4u);
	EXPECT_EQ(After.BoundBuilds, Before.BoundBuilds);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, MaintainsSymmetricOverlapPairsAcrossMovementFiltersAndBodyRecreation)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* A = AddWorldBox(*World, {}, FVector3(1));
	auto* B = AddWorldBox(*World, {}, FVector3(1));
	const TObjectKey<DPrimitiveComponent> AKey(A), BKey(B);
	A->SetCollisionResponseToChannel(B->GetCollisionObjectType(), ECollisionResponse::Overlap);
	std::vector<bool> AEvents, BEvents;
	auto Bind = [](DPrimitiveComponent& Component, TObjectKey<DPrimitiveComponent> Peer, std::vector<bool>& Events) {
		Component.OnComponentBeginOverlap.AddLambda([Peer, &Events](DPrimitiveComponent&, auto Other) {
			EXPECT_EQ(Other, Peer);
			Events.push_back(true);
		});
		Component.OnComponentEndOverlap.AddLambda([Peer, &Events](DPrimitiveComponent&, auto Other) {
			EXPECT_EQ(Other, Peer);
			Events.push_back(false);
		});
	};
	Bind(*A, BKey, AEvents);
	Bind(*B, AKey, BEvents);
	auto CheckPair = [&](bool bExpected) {
		EXPECT_EQ(A->GetOverlappingComponents().contains(BKey), bExpected);
		EXPECT_EQ(B->GetOverlappingComponents().contains(AKey), bExpected);
	};
	CheckPair(false);
	World->BeginPlay({});
	CheckPair(true);
	EXPECT_EQ(AEvents, (std::vector<bool>{true}));
	EXPECT_EQ(BEvents, AEvents);

	const auto BHandle = B->GetPhysicsActorHandle();
	B->SetCollisionObjectType(ECollisionChannel::Pawn);
	CheckPair(false);
	B->SetCollisionObjectType(ECollisionChannel::WorldStatic);
	CheckPair(true);
	B->SetCollisionResponseToChannel(ECollisionChannel::Camera, ECollisionResponse::Ignore);
	EXPECT_EQ(B->GetPhysicsActorHandle(), BHandle);
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(AEvents, (std::vector<bool>{true, false, true}));
	EXPECT_EQ(BEvents, AEvents);
	A->RecreatePhysicsState();
	B->SetBoxHalfExtent(FVector3(1.25));
	A->SetWorldLocation({0.1, 0.0, 0.0});
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(AEvents.size(), 3u);
	B->SetWorldLocation({5.0, 0.0, 0.0});
	CheckPair(false);
	B->SetWorldLocation({});
	CheckPair(true);
	B->SetGenerateOverlapEvents(false);
	CheckPair(false);
	B->SetGenerateOverlapEvents(true);
	CheckPair(true);
	B->SetCollisionResponseToChannel(A->GetCollisionObjectType(), ECollisionResponse::Ignore);
	CheckPair(false);
	B->SetCollisionProfileName(CollisionProfile::WorldStatic);
	CheckPair(true);
	A->UnregisterComponent();
	CheckPair(false);
	A->RegisterComponent();
	CheckPair(true);
	A->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	CheckPair(false);
	A->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	CheckPair(true);
	A->SetCollisionProfileName(CollisionProfile::WorldStatic);
	CheckPair(false);
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(AEvents, (std::vector<bool>{true, false, true, false, true, false, true, false, true, false, true, false, true, false}));
	EXPECT_EQ(BEvents, AEvents);

	A->SetCollisionProfileName(CollisionProfile::Trigger);
	CheckPair(true);
	World->EndPlay();
	CheckPair(false);
	World->BeginPlay({});
	CheckPair(true);
	EXPECT_EQ(AEvents.size(), 15u);
	EXPECT_EQ(BEvents, AEvents);
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, ActorOverlapTracksFirstAndLastComponentPairUsingActualOwners)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	const FVector3 Away(-10.0, 0.0, 0.0);
	auto* Trigger = AddWorldBox(*World, Away, FVector3(1));
	auto* First = AddWorldBox(*World, {}, FVector3(1));
	auto* A = Trigger->GetOwner();
	auto* B = First->GetOwner();
	auto* Second = Cast<DBoxComponent>(B->AddInstanceComponent(DBoxComponent::StaticClass(), "Second"));
	auto* SameOwner = Cast<DBoxComponent>(A->AddInstanceComponent(DBoxComponent::StaticClass(), "SameOwner"));
	ASSERT_TRUE(Second && SameOwner);
	auto* Source = World->SpawnActor<ACameraActor>("SharedSource");
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	for (auto* Box : {Second, SameOwner})
	{
		Box->SetBoxHalfExtent(FVector3(1));
		Box->SetCollisionProfileName(CollisionProfile::WorldStatic);
	}
	SameOwner->SetWorldLocation({20.0, 0.0, 0.0});
	for (auto* Box : {Trigger, First, Second}) Box->SetPhysicsSourceObject(Source);

	std::string Events;
	for (auto* Box : {Trigger, First, Second, SameOwner})
	{
		Box->OnComponentBeginOverlap.AddLambda([&](auto&, auto) { Events += '+'; });
		Box->OnComponentEndOverlap.AddLambda([&](auto&, auto) { Events += '-'; });
	}
	auto BindActor = [&](AActor* Owner, AActor* Other, char Begin, char End) {
		auto Record = [&, Owner, Other](AActor& Self, TObjectKey<AActor> Peer, char Event) {
			EXPECT_EQ(&Self, Owner);
			EXPECT_EQ(Peer.ResolveObjectPtr(), Other);
			Events += Event;
		};
		Owner->OnActorBeginOverlap.AddLambda([=](auto& Self, auto Peer) { Record(Self, Peer, Begin); });
		Owner->OnActorEndOverlap.AddLambda([=](auto& Self, auto Peer) { Record(Self, Peer, End); });
	};
	BindActor(A, B, 'A', 'a');
	BindActor(B, A, 'B', 'b');
	BindActor(Source, nullptr, 'S', 's');
	auto Check = [&](bool bOverlapping, const char* Expected) {
		EXPECT_EQ(A->IsOverlappingActor(B), bOverlapping);
		EXPECT_EQ(B->IsOverlappingActor(A), bOverlapping);
		EXPECT_FALSE(Source->IsOverlappingActor(A));
		World->Tick({.DeltaSeconds = 0.01f});
		EXPECT_EQ(Events, Expected);
		Events.clear();
	};
	World->BeginPlay({});
	Trigger->SetWorldLocation({});
	Check(true, "++AB++");
	First->SetWorldLocation(Away);
	Check(true, "--");
	First->SetWorldLocation({});
	Check(true, "++");
	Trigger->SetWorldLocation(Away);
	Check(false, "----ab");
	Trigger->SetWorldLocation({});
	Trigger->SetWorldLocation(Away);
	Check(false, "++AB++----ab");
	Trigger->SetWorldLocation(SameOwner->GetWorldLocation());
	Check(false, "++");
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, SweptMoveDeliversTransientComponentPairsAndOneActorTransition)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Mover = AddWorldBox(*World, {-10, 0, 0}, FVector3(0.5));
	auto* Far = AddWorldBox(*World, {3, 0, 0}, FVector3(0.5));
	auto* Near = Cast<DBoxComponent>(Far->GetOwner()->AddInstanceComponent(DBoxComponent::StaticClass(), "Near"));
	ASSERT_NE(Near, nullptr);
	Near->SetBoxHalfExtent(FVector3(0.5));
	Near->SetWorldLocation({-3, 0, 0});
	Far->SetCollisionProfileName(CollisionProfile::Trigger);
	Near->SetCollisionProfileName(CollisionProfile::Trigger);
	std::string Events;
	Mover->OnComponentBeginOverlap.AddLambda([&](auto&, auto Peer) {
		Events += Peer.ResolveObjectPtr() == Near ? 'N' : 'F';
	});
	Mover->OnComponentEndOverlap.AddLambda([&](auto&, auto) { Events += '-'; });
	for (auto* Trigger : {Near, Far})
	{
		Trigger->OnComponentBeginOverlap.AddLambda([&](auto&, auto Peer) {
			EXPECT_EQ(Peer.ResolveObjectPtr(), Mover);
			Events += '+';
		});
		Trigger->OnComponentEndOverlap.AddLambda([&](auto&, auto Peer) {
			EXPECT_EQ(Peer.ResolveObjectPtr(), Mover);
			Events += '-';
		});
	}
	for (auto* Actor : {Mover->GetOwner(), Near->GetOwner()})
	{
		Actor->OnActorBeginOverlap.AddLambda([&](auto&, auto) { Events += 'A'; });
		Actor->OnActorEndOverlap.AddLambda([&](auto&, auto) { Events += 'a'; });
	}
	auto Check = [&](const char* Expected) {
		World->Tick({.DeltaSeconds = 0.01f});
		EXPECT_EQ(Events, Expected);
		Events.clear();
	};
	World->BeginPlay({});
	DSceneComponent& Component = *Mover;
	auto MoveTo = [&](double X, bool bSweep) {
		EXPECT_TRUE(Component.MoveComponent(FVector3(X, 0, 0) - Component.GetWorldLocation(),
			Component.GetWorldRotation(), bSweep));
	};
	MoveTo(10, true);
	EXPECT_FALSE(Mover->GetOwner()->IsOverlappingActor(Near->GetOwner()));
	Check("N+AAF+----aa");
	MoveTo(-10, false);
	Check("");
	MoveTo(3, true);
	EXPECT_TRUE(Mover->GetOwner()->IsOverlappingActor(Far->GetOwner()));
	Check("N+AAF+--");
	MoveTo(4.5, true);
	Check("--aa");
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, ComponentSweepIgnoresPublishedSourceForTouchesAndBlocksButKeepsEndpointOwnership)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Mover = AddWorldBox(*World, {}, FVector3(0.5));
	auto* Trigger = AddWorldBox(*World, {3, 0, 0}, FVector3(0.5));
	auto* Blocker = AddWorldBox(*World, {5, 0, 0}, FVector3(0.5));
	auto* Wall = AddWorldBox(*World, {9, 0, 0}, FVector3(0.5));
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	auto* Shared = World->SpawnActor<AActor>("Source");
	for (auto* Box : {Mover, Trigger, Blocker}) Box->SetPhysicsSourceObject(Shared);
	std::string Events;
	Mover->OnComponentBeginOverlap.AddLambda([&](auto&, auto Peer) {
		EXPECT_EQ(Peer.ResolveObjectPtr(), Trigger);
		Events += '+';
	});
	Mover->GetOwner()->OnActorBeginOverlap.AddLambda([&](auto&, auto Peer) {
		EXPECT_EQ(Peer.ResolveObjectPtr(), Trigger->GetOwner());
		Events += 'A';
	});
	World->BeginPlay({});
	FHitResult Hit;
	Mover->SetWorldLocation({12, 0, 0}, true, &Hit);
	EXPECT_EQ(Hit.Component, Wall);
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_TRUE(Events.empty());
	Mover->SetWorldLocation({3, 0, 0}, true, &Hit);
	EXPECT_FALSE(Hit.bBlockingHit);
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, "+A");
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, SweptMoveStopsAtBlockAndOnlyReportsEnabledTouchesOnAcceptedPath)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Mover = AddWorldBox(*World, {}, FVector3(0.5));
	auto* Wall = AddWorldBox(*World, {5, 0, 0}, FVector3(0.5));
	auto* Before = AddWorldBox(*World, {2, 0, 0}, FVector3(0.2));
	auto* After = AddWorldBox(*World, {7, 0, 0}, FVector3(0.2));
	auto* Muted = AddWorldBox(*World, {1, 0, 0}, FVector3(0.2));
	for (auto* Box : {Before, After, Muted}) Box->SetCollisionProfileName(CollisionProfile::Trigger);
	Muted->SetGenerateOverlapEvents(false);
	std::string Events;
	Mover->OnComponentBeginOverlap.AddLambda([&](auto&, auto Peer) {
		EXPECT_EQ(Peer.ResolveObjectPtr(), Before);
		Events += '+';
	});
	Mover->OnComponentEndOverlap.AddLambda([&](auto&, auto Peer) {
		EXPECT_EQ(Peer.ResolveObjectPtr(), Before);
		Events += '-';
	});
	World->BeginPlay({});
	FHitResult Hit;
	ASSERT_TRUE(Mover->MoveComponent({10, 0, 0}, Mover->GetWorldRotation(), true, &Hit));
	EXPECT_TRUE(Hit.bBlockingHit);
	EXPECT_EQ(Hit.Component, Wall);
	EXPECT_NEAR(Hit.Time, 0.4, 1.e-6);
	EXPECT_NEAR(Mover->GetWorldLocation().x, 4.0, 1.e-5);
	EXPECT_TRUE(Mover->GetOverlappingComponents().empty());
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, "+-");
	Events.clear();
	Mover->SetGenerateOverlapEvents(false);
	ASSERT_TRUE(Mover->MoveComponent({-4, 0, 0}, Mover->GetWorldRotation(), true, &Hit));
	EXPECT_FALSE(Hit.bBlockingHit);
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_TRUE(Events.empty());
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, ActorLocationAndWorldOffsetSweepOnlyTheRootAndReconcileChildEndpoints)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Actor = World->SpawnActor<AActor>("Mover");
	auto AddBox = [&](const char* Name) {
		auto* Box = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), Name));
		Box->SetBoxHalfExtent(FVector3(0.5));
		Box->SetCollisionProfileName(CollisionProfile::WorldStatic);
		return Box;
	};
	auto* Root = AddBox("Root");
	auto* Child = AddBox("Child");
	ASSERT_EQ(Actor->GetRootComponent(), Root);
	ASSERT_EQ(Child->GetAttachParent(), Root);
	Child->SetRelativeLocation({0, 5, 0});
	ASSERT_TRUE(Actor->SetActorLocation({-4, 0, 0}));
	auto* RootWall = AddWorldBox(*World, {4, 0, 0}, FVector3(0.5));
	AddWorldBox(*World, {-2, 5, 0}, FVector3(0.5));
	auto* RootTrigger = AddWorldBox(*World, {-1, 0, 0}, FVector3(0.25));
	auto* ChildPass = AddWorldBox(*World, {0, 5, 0}, FVector3(0.25));
	auto* ChildEnd = AddWorldBox(*World, {3, 5, 0}, FVector3(0.25));
	for (auto* Box : {RootTrigger, ChildPass, ChildEnd}) Box->SetCollisionProfileName(CollisionProfile::Trigger);

	std::string RootEvents, ChildEvents;
	auto Observe = [](DBoxComponent& Box, DBoxComponent* ExpectedPeer, std::string& Events) {
		Box.OnComponentBeginOverlap.AddLambda([ExpectedPeer, &Events](auto&, auto Peer) {
			EXPECT_EQ(Peer.ResolveObjectPtr(), ExpectedPeer);
			Events += '+';
		});
		Box.OnComponentEndOverlap.AddLambda([ExpectedPeer, &Events](auto&, auto Peer) {
			EXPECT_EQ(Peer.ResolveObjectPtr(), ExpectedPeer);
			Events += '-';
		});
	};
	Observe(*Root, RootTrigger, RootEvents);
	Observe(*Child, ChildEnd, ChildEvents);
	World->BeginPlay({});
	for (const bool bUseOffset : {false, true})
	{
		FHitResult Hit;
		if (bUseOffset) Actor->AddActorWorldOffset({12, 0, 0}, true, &Hit);
		else EXPECT_TRUE(Actor->SetActorLocation({8, 0, 0}, true, &Hit));
		EXPECT_TRUE(Hit.bBlockingHit);
		EXPECT_EQ(Hit.Component, RootWall);
		EXPECT_NEAR(Hit.Time, 7.0 / 12.0, 1.e-6);
		EXPECT_NEAR(Root->GetWorldLocation().x, 3.0, 1.e-6);
		EXPECT_EQ(Child->GetWorldLocation(), Root->GetWorldLocation() + FVector3(0, 5, 0));
		EXPECT_TRUE(Actor->IsOverlappingActor(ChildEnd->GetOwner()));
		World->Tick({.DeltaSeconds = 0.01f});
		EXPECT_EQ(RootEvents, "+-");
		EXPECT_EQ(ChildEvents, "+");
		Actor->AddActorWorldOffset({-7, 0, 0});
		World->Tick({.DeltaSeconds = 0.01f});
		EXPECT_EQ(RootEvents, "+-");
		EXPECT_EQ(ChildEvents, "+-");
		RootEvents.clear();
		ChildEvents.clear();
	}
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, AttachedPrimitiveSweepsWhenSetWorldLocationTargetsItDirectly)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Child = AddWorldBox(*World, {}, FVector3(0.5));
	auto* Actor = Child->GetOwner();
	auto* Root = Actor->GetRootComponent();
	ASSERT_EQ(Child->GetAttachParent(), Root);
	Root->SetWorldRotation(Math::MakeQuaternionFromAxisAngleDegrees(90.0, FVectorConstants::Up));
	auto* Wall = AddWorldBox(*World, {5, 0, 0}, FVector3(0.5));
	World->BeginPlay({});
	FHitResult Hit;
	Child->SetWorldLocation({10, 0, 0}, true, &Hit);
	EXPECT_EQ(Hit.Component, Wall);
	EXPECT_NEAR(Child->GetWorldLocation().x, 4.0, 1.e-6);
	EXPECT_NEAR(Child->GetRelativeLocation().y, -4.0, 1.e-6);
	EXPECT_EQ(Root->GetWorldLocation(), FVector3(0));
	// A plain scene root carries its colliding child through the same wall.
	Actor->AddActorWorldOffset({10, 0, 0}, true, &Hit);
	EXPECT_FALSE(Hit.bBlockingHit);
	EXPECT_EQ(Hit.Component, nullptr);
	EXPECT_NEAR(Child->GetWorldLocation().x, 14.0, 1.e-6);
	EXPECT_NEAR(Root->GetWorldLocation().x, 10.0, 1.e-6);
	auto* Empty = World->SpawnActor<AActor>("NoRoot");
	Hit.bBlockingHit = true;
	EXPECT_FALSE(Empty->SetActorLocation({}, true, &Hit));
	EXPECT_FALSE(Hit.bBlockingHit);
	Hit.Component = Wall;
	Empty->AddActorWorldOffset({1, 0, 0}, true, &Hit);
	EXPECT_EQ(Hit.Component, nullptr);
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, MovingAttachmentsDoesNotCompareParentEndpointWithChildStart)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Actor = World->SpawnActor<AActor>("Mover");
	auto* Root = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Root"));
	auto* Child = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Child"));
	ASSERT_TRUE(Root && Child);
	for (auto* Box : {Root, Child}) Box->SetBoxHalfExtent(FVector3(0.5));
	Root->SetCollisionProfileName(CollisionProfile::Trigger);
	Child->SetCollisionProfileName(CollisionProfile::WorldStatic);
	Child->SetRelativeLocation({4, 0, 0});
	int Events = 0;
	Root->OnComponentBeginOverlap.AddLambda([&](auto&, auto) { ++Events; });
	Root->OnComponentEndOverlap.AddLambda([&](auto&, auto) { ++Events; });
	World->BeginPlay({});
	Actor->AddActorWorldOffset({4, 0, 0}, true);
	EXPECT_EQ(Child->GetWorldLocation(), FVector3(8, 0, 0));
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, 0);
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, ActorBeginListenerCanDestroyPeerBeforeItsDelegateRuns)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* Trigger = AddWorldBox(*World, {}, FVector3(1));
	auto* Target = AddWorldBox(*World, {10.0, 0.0, 0.0}, FVector3(1));
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	const TObjectKey<AActor> PeerKey(Target->GetOwner());
	std::string Events;
	Target->GetOwner()->OnActorBeginOverlap.AddLambda([&](auto&, auto) { Events += 'B'; });
	Target->GetOwner()->OnActorEndOverlap.AddLambda([&](auto&, auto) { Events += 'b'; });
	Trigger->GetOwner()->OnActorBeginOverlap.AddLambda([&](AActor&, auto Peer) {
		EXPECT_EQ(Peer, PeerKey);
		Events += 'A';
		EXPECT_TRUE(World->DestroyActor(Peer.ResolveObjectPtr()));
	});
	Trigger->GetOwner()->OnActorEndOverlap.AddLambda([&](AActor&, auto Peer) {
		EXPECT_EQ(Peer, PeerKey);
		EXPECT_EQ(Peer.ResolveObjectPtr(), nullptr);
		Events += 'a';
	});
	World->BeginPlay({});
	Trigger->SetWorldLocation(Target->GetWorldLocation());
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, "A");
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, "Aa");
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, OverlapListenerCanDestroyPeerWithoutRecursiveOrStaleNotification)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* A = AddWorldBox(*World, {}, FVector3(1));
	auto* B = AddWorldBox(*World, {10.0, 0.0, 0.0}, FVector3(1));
	A->SetCollisionProfileName(CollisionProfile::Trigger);
	const TObjectKey<DPrimitiveComponent> BKey(B);
	std::vector<bool> Events;
	int BNotifications = 0;
	B->OnComponentBeginOverlap.AddLambda([&](DPrimitiveComponent&, auto) { ++BNotifications; });
	B->OnComponentEndOverlap.AddLambda([&](DPrimitiveComponent&, auto) { ++BNotifications; });
	A->OnComponentBeginOverlap.AddLambda([&](DPrimitiveComponent& Self, auto Peer) {
		EXPECT_TRUE(Self.GetOverlappingComponents().contains(Peer));
		ASSERT_EQ(Peer.ResolveObjectPtr(), B);
		Events.push_back(true);
		B->DestroyComponent();
		EXPECT_TRUE(Self.GetOverlappingComponents().empty());
	});
	A->OnComponentEndOverlap.AddLambda([&](DPrimitiveComponent&, auto Peer) {
		EXPECT_EQ(Peer, BKey);
		EXPECT_EQ(Peer.ResolveObjectPtr(), nullptr);
		Events.push_back(false);
	});
	World->BeginPlay({});
	A->SetWorldLocation({10.0, 0.0, 0.0});
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, (std::vector<bool>{true}));
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, (std::vector<bool>{true, false}));
	EXPECT_EQ(BNotifications, 0);
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, QueriesRemainAvailableWhenSimulationIsDisabledOrPaused)
{
	Durin::DWorld* World = CreatePhysicsWorld();
	AddWorldBox(*World, {0.0, 0.0, -0.5}, {5.0, 5.0, 0.5});
	World->SetPhysicsSimulationEnabled(false);
	World->SetPaused(true);
	Durin::FHitResult Hit;
	EXPECT_TRUE(World->LineTraceSingleByChannel(
		Hit, {0.0, 0.0, 2.0}, {0.0, 0.0, -2.0}, Durin::ECollisionChannel::Visibility));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, CollisionDebugSnapshotIsBoundedAndDisabledByDefault)
{
	Durin::DWorld* World = CreatePhysicsWorld();
	Durin::DBoxComponent* Box = AddWorldBox(*World, {0.0, 0.0, 0.0}, {1.0, 1.0, 1.0});
	EXPECT_TRUE(World->CaptureCollisionDebugSnapshot().Bodies.empty());
	World->SetCollisionDebugDrawEnabled(true);
	Durin::FHitResult Hit;
	ASSERT_TRUE(World->LineTraceSingleByChannel(
		Hit, {-2.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, Durin::ECollisionChannel::Visibility));
	const Durin::FCollisionDebugSnapshot Snapshot = World->CaptureCollisionDebugSnapshot();
	ASSERT_EQ(Snapshot.Bodies.size(), 1u);
	EXPECT_EQ(Snapshot.Bodies.front().Component, Box);
	EXPECT_TRUE(Snapshot.LastBlockingHit.has_value());
	std::vector<Durin::FVector3> DebugVertices;
	std::vector<uint32> DebugIndices;
	for (uint32 Index = 0; Index < 300; ++Index)
	{
		const uint32 First = static_cast<uint32>(DebugVertices.size());
		const double X = static_cast<double>(Index) * 2.0;
		const double Z = static_cast<double>(Index & 1u);
		DebugVertices.insert(DebugVertices.end(), {{X, 0.0, Z}, {X + 1.0, 0.0, Z}, {X, 1.0, Z}});
		DebugIndices.insert(DebugIndices.end(), {First, First + 1, First + 2});
	}
	Durin::FPhysicsBodyDesc FeatureBody;
	FeatureBody.ComplexGeometry = Durin::FCollisionGeometryRef::BuildTriangleMesh(DebugVertices, DebugIndices);
	FeatureBody.SimpleTransform = Durin::FTransform();
	Durin::FPhysicsBodyDesc PublishedBox;
	ASSERT_TRUE(Box->BuildPhysicsBodyDesc(PublishedBox));
	FeatureBody.ComponentID = PublishedBox.ComponentID;
	ASSERT_TRUE(World->GetPhysicsScene().AddBody(FeatureBody).IsValid());
	const Durin::FCollisionDebugSnapshot FeatureSnapshot = World->CaptureCollisionDebugSnapshot();
	const auto Feature = std::ranges::find_if(FeatureSnapshot.Bodies, [](const Durin::FCollisionDebugBody& Body) {
		return Body.GeometryKind == Durin::ECollisionGeometryKind::TriangleMesh;
	});
	ASSERT_NE(Feature, FeatureSnapshot.Bodies.end());
	EXPECT_FALSE(Feature->bHasPrimitiveShape);
	EXPECT_EQ(Feature->TotalTriangles, 300u);
	EXPECT_EQ(Feature->TriangleSample.size(), 256u);
	Durin::FPhysicsBodyDesc DebugBody = MakeBoxBody({10.0, 0.0, 0.0});
	DebugBody.ComponentID = PublishedBox.ComponentID;
	for (size_t Index = 0; Index < 4096; ++Index)
	{
		DebugBody.SimpleTransform.Translation.x = 10.0 + static_cast<double>(Index);
		ASSERT_TRUE(World->GetPhysicsScene().AddBody(DebugBody).IsValid());
	}
	EXPECT_EQ(World->CaptureCollisionDebugSnapshot().Bodies.size(), 4096u);
	World->SetCollisionDebugDrawEnabled(false);
	EXPECT_TRUE(World->CaptureCollisionDebugSnapshot().Bodies.empty());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, StaticMeshCollisionPolicyRepublishesSharedSceneGeometry)
{
	Durin::FModuleManager::Get().LoadModule("MeshBuilder");
	Durin::DWorld* FirstWorld = CreatePhysicsWorld();
	Durin::DWorld* SecondWorld = CreatePhysicsWorld();
	if (!Durin::IsTaskSchedulerRunning()) ASSERT_TRUE(Durin::InitializeTaskScheduler(2));
	if (!Durin::FAssetCompilingManager::Get().IsAcceptingRequests())
		Durin::InitializeAssetCompilingManager();
	std::string Error;
	Durin::DStaticMesh* Mesh = Durin::NewObject<Durin::DStaticMesh>(FirstWorld, "SceneCollisionMesh");
	Durin::FMeshDescription Imported;
	Imported.PolygonGroups.push_back({"Default", 0, "Default"});
	Durin::FMeshDescriptionSection& ImportedMesh = Imported.Sections.emplace_back();
	ImportedMesh.Name = "Tetrahedron";
	ImportedMesh.Positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	ImportedMesh.Indices = {0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3};
	ImportedMesh.SourceMaterialIndex = 0;
	const auto SynchronousBuild1 = Durin::FStaticMeshTestAccess::Build(Mesh, std::move(Imported));
	ASSERT_TRUE(SynchronousBuild1) << SynchronousBuild1.error();
	Mesh->SetCollisionSourceMode(Durin::EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->GetBodySetup()->FinishPhysicsMeshes();
	ASSERT_EQ(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Ready)
		<< (Mesh->GetCollisionBuildError() ? *Mesh->GetCollisionBuildError() : std::string{});
	auto AddMesh = [&](Durin::DWorld& World, std::string_view Name) {
		auto* Actor = World.SpawnActor<Durin::AStaticMeshActor>(Durin::FName(Name));
		Actor->GetStaticMeshComponent()->SetStaticMesh(Mesh);
		return Actor->GetStaticMeshComponent();
	};
	Durin::DStaticMeshComponent* First = AddMesh(*FirstWorld, "FirstCollisionOwner");
	Durin::DStaticMeshComponent* Second = AddMesh(*SecondWorld, "SecondCollisionOwner");
	ASSERT_TRUE(First->GetPhysicsActorHandle().IsValid());
	ASSERT_TRUE(Second->GetPhysicsActorHandle().IsValid());
	EXPECT_EQ(First->GetCollisionProfileName(), Durin::CollisionProfile::WorldStatic);
	EXPECT_EQ(First->GetPublishedBodySetupRevision(), Mesh->GetBodySetup()->GetRevision());
	const auto FirstBodies = FirstWorld->GetPhysicsScene().CaptureBodies();
	const auto SecondBodies = SecondWorld->GetPhysicsScene().CaptureBodies();
	ASSERT_EQ(FirstBodies.size(), 1u);
	ASSERT_EQ(SecondBodies.size(), 1u);
	EXPECT_EQ(FirstBodies.front().Desc.SimpleGeometry.GetIdentity(), SecondBodies.front().Desc.SimpleGeometry.GetIdentity());
	EXPECT_EQ(FirstWorld->GetPhysicsScene().CaptureQueryDiagnostics().Mutations.UniqueGeometryResources, 1u);
	EXPECT_EQ(SecondWorld->GetPhysicsScene().CaptureQueryDiagnostics().Mutations.UniqueGeometryResources, 1u);
	const auto* OriginalRender = Mesh->GetRenderData();
	const auto RenderRevision = Mesh->GetRenderResourceStatus().Revision;
	Mesh->RebuildCollision();
	EXPECT_EQ(FirstWorld->GetPhysicsScene().GetBodyCount(), 0u);
	EXPECT_EQ(SecondWorld->GetPhysicsScene().GetBodyCount(), 0u);
	EXPECT_EQ(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Pending);
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->GetBodySetup()->FinishPhysicsMeshes();
	EXPECT_EQ(FirstWorld->GetPhysicsScene().GetBodyCount(), 1u);
	EXPECT_EQ(SecondWorld->GetPhysicsScene().GetBodyCount(), 1u);
	const auto QueryRequest = Mesh->GetBodySetup()->GetPhysicsMeshRequestGeneration();
	const auto QueryBuild = Mesh->GetBodySetup()->GetCollisionBuildRevision();
	const auto QueryGeometry = Mesh->GetBodySetup()->GetResidentComplexGeometry();
	Mesh->GetBodySetup()->SetCollisionQueryPolicy(Durin::EBodySetupCollisionQueryPolicy::ComplexOnly);
	EXPECT_EQ(FirstWorld->GetPhysicsScene().GetBodyCount(), 1u);
	EXPECT_EQ(Mesh->GetBodySetup()->GetPhysicsMeshRequestGeneration(), QueryRequest);
	EXPECT_EQ(Mesh->GetBodySetup()->GetCollisionBuildRevision(), QueryBuild);
	EXPECT_EQ(Mesh->GetBodySetup()->GetResidentComplexGeometry().GetIdentity(), QueryGeometry.GetIdentity());
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->GetBodySetup()->FinishPhysicsMeshes();
	EXPECT_EQ(FirstWorld->GetPhysicsScene().GetBodyCount(), 1u);
	Mesh->GetBodySetup()->SetCollisionQueryPolicy(Durin::EBodySetupCollisionQueryPolicy::SimpleAndComplex);
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->GetBodySetup()->FinishPhysicsMeshes();
	EXPECT_EQ(Mesh->GetRenderData(), OriginalRender);
	EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, RenderRevision);
	const auto CollisionRevision = Mesh->GetBodySetup()->GetCollisionBuildRevision();
	const auto FirstBody = First->GetPhysicsActorHandle();
	const auto SecondBody = Second->GetPhysicsActorHandle();
	ASSERT_TRUE(Mesh->Build(Durin::EStaticMeshBuildMode::Synchronous));
	EXPECT_EQ(Mesh->GetBodySetup()->GetCollisionBuildRevision(), CollisionRevision);
	EXPECT_EQ(FirstWorld->GetPhysicsScene().GetBodyCount(), 1u);
	EXPECT_EQ(SecondWorld->GetPhysicsScene().GetBodyCount(), 1u);
	EXPECT_EQ(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Ready);
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->GetBodySetup()->FinishPhysicsMeshes();
	EXPECT_EQ(Mesh->GetBodySetup()->GetCollisionBuildRevision(), CollisionRevision);
	EXPECT_TRUE(FirstWorld->GetPhysicsScene().ContainsBody(FirstBody));
	EXPECT_TRUE(SecondWorld->GetPhysicsScene().ContainsBody(SecondBody));
	const std::optional<Durin::FBox> Bounds = Mesh->GetLOD0LocalBounds();
	ASSERT_TRUE(Bounds.has_value());
	const Durin::FVector3 Center = Bounds->GetCenter();
	Durin::FHitResult Hit;
	EXPECT_FALSE(FirstWorld->LineTraceSingleByChannel(
		Hit, {Bounds->Min.x - 1.0, Center.y, Center.z},
		{Bounds->Max.x + 1.0, Center.y, Center.z}, Durin::ECollisionChannel::Visibility));
	Durin::FCollisionQueryParams ComplexQuery;
	ComplexQuery.Complexity = Durin::EPhysicsQueryComplexity::Complex;
	ASSERT_TRUE(FirstWorld->LineTraceSingleByChannel(
		Hit, {Bounds->Min.x - 1.0, Center.y, Center.z},
		{Bounds->Max.x + 1.0, Center.y, Center.z}, Durin::ECollisionChannel::Visibility, ComplexQuery));
	EXPECT_EQ(Hit.Component, First);
	ASSERT_TRUE(SecondWorld->LineTraceSingleByChannel(
		Hit, {Bounds->Min.x - 1.0, Center.y, Center.z},
		{Bounds->Max.x + 1.0, Center.y, Center.z}, Durin::ECollisionChannel::Visibility, ComplexQuery));
	EXPECT_EQ(Hit.Component, Second);

	Mesh->SetCollisionQueryPolicy(Durin::EBodySetupCollisionQueryPolicy::SimpleOnly);
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->GetBodySetup()->FinishPhysicsMeshes();
	ASSERT_EQ(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Ready)
		<< (Mesh->GetCollisionBuildError() ? *Mesh->GetCollisionBuildError() : std::string{});
	EXPECT_FALSE(First->GetPhysicsActorHandle().IsValid());
	EXPECT_FALSE(Second->GetPhysicsActorHandle().IsValid());
	EXPECT_EQ(First->GetCollisionProfileName(), Durin::CollisionProfile::WorldStatic);
	Mesh->SetCollisionQueryPolicy(Durin::EBodySetupCollisionQueryPolicy::ComplexOnly);
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->GetBodySetup()->FinishPhysicsMeshes();
	ASSERT_EQ(Mesh->GetCollisionBuildStatus(), Durin::EPhysicsMeshBuildStatus::Ready)
		<< (Mesh->GetCollisionBuildError() ? *Mesh->GetCollisionBuildError() : std::string{});
	EXPECT_TRUE(First->GetPhysicsActorHandle().IsValid());
	EXPECT_TRUE(Second->GetPhysicsActorHandle().IsValid());
	EXPECT_EQ(First->GetPublishedBodySetupRevision(), Mesh->GetBodySetup()->GetRevision());

	First->SetStaticMesh(nullptr);
	EXPECT_FALSE(First->GetPhysicsActorHandle().IsValid());
	EXPECT_TRUE(Second->GetPhysicsActorHandle().IsValid());
	Durin::MarkObjectHierarchyAsGarbage(FirstWorld);
	Durin::MarkObjectHierarchyAsGarbage(SecondWorld);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsBodySetupTests, SharesAssetGeometryWhileInstancesKeepDistinctHandles)
{
	Durin::DWorld* World = CreatePhysicsWorld();
	auto* Mesh = Durin::NewObject<Durin::DStaticMesh>(World, "SharedCollisionMesh");
	auto* Setup = Durin::NewObject<Durin::DBodySetup>(Mesh, "BodySetup");
	ASSERT_TRUE(Setup->SetBox({0.5, 0.5, 0.5}));
	ASSERT_TRUE(Mesh->SetBodySetup(Setup));
	auto* First = World->SpawnActor<Durin::AStaticMeshActor>("First");
	auto* Second = World->SpawnActor<Durin::AStaticMeshActor>("Second");
	First->GetStaticMeshComponent()->SetStaticMesh(Mesh);
	Second->GetStaticMeshComponent()->SetStaticMesh(Mesh);
	Second->GetStaticMeshComponent()->SetWorldLocation({2.0, 0.0, 0.0});
	EXPECT_EQ(First->GetStaticMeshComponent()->GetPhysicsBodyMotionType(),
		Durin::EPhysicsBodyMotionType::Static);
	EXPECT_EQ(Second->GetStaticMeshComponent()->GetPhysicsBodyMotionType(),
		Durin::EPhysicsBodyMotionType::Static);
	EXPECT_EQ(First->GetStaticMeshComponent()->GetBodySetup(), Setup);
	EXPECT_EQ(Second->GetStaticMeshComponent()->GetBodySetup(), Setup);
	EXPECT_NE(First->GetStaticMeshComponent()->GetPhysicsActorHandle(),
		Second->GetStaticMeshComponent()->GetPhysicsActorHandle());
	EXPECT_EQ(World->GetPhysicsScene().GetBodyCount(), 2u);
	const std::vector<Durin::FPhysicsBodySnapshot> SharedBodies = World->GetPhysicsScene().CaptureBodies();
	ASSERT_EQ(SharedBodies.size(), 2u);
	EXPECT_EQ(SharedBodies[0].Desc.SimpleGeometry.GetIdentity(), SharedBodies[1].Desc.SimpleGeometry.GetIdentity());
	auto* RenderOnlyOwner = World->SpawnActor<Durin::ACameraActor>("RenderOnlyOwner");
	auto* RenderOnly = Durin::Cast<Durin::DStaticMeshComponent>(
		RenderOnlyOwner->AddInstanceComponent(Durin::DStaticMeshComponent::StaticClass(), "RenderOnly"));
	ASSERT_NE(RenderOnly, nullptr);
	RenderOnly->SetStaticMesh(Mesh);
	EXPECT_EQ(RenderOnly->GetCollisionEnabled(), Durin::ECollisionEnabled::NoCollision);
	EXPECT_FALSE(RenderOnly->GetPhysicsActorHandle().IsValid());
	EXPECT_EQ(World->GetPhysicsScene().GetBodyCount(), 2u);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsCollisionGeometryResourceTests, ValidatesIdentityBoundsChildrenAndRetainedBytes)
{
	static_assert(sizeof(Durin::FCollisionGeometryRef) == 16);
	static_assert(sizeof(Durin::FCollisionGeometryChild) == 128);
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakePrimitive({}).IsValid());
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeCompound({}).IsValid());
	std::vector<Durin::FCollisionGeometryChild> Children(65);
	for (Durin::FCollisionGeometryChild& Child : Children)
		Child.Shape = Durin::FCollisionShape::MakeSphere(0.5);
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeCompound(Children).IsValid());

	Children.resize(64);
	for (uint32 Index = 0; Index < Children.size(); ++Index)
	{
		Children[Index].LocalTransform.Translation = {static_cast<double>(Index), 0.0, 0.0};
	}
	const Durin::FCollisionGeometryRef Compound = Durin::FCollisionGeometryRef::MakeCompound(Children);
	ASSERT_TRUE(Compound.IsValid());
	EXPECT_NE(Compound.GetIdentity(), 0u);
	EXPECT_EQ(Compound.GetChildCount(), 64u);
	EXPECT_EQ(Compound.GetRetainedBytes(), ExpectedCompoundRetainedBytes);
	Durin::FVector3 Min;
	Durin::FVector3 Max;
	ASSERT_TRUE(Compound.GetLocalBounds(Min, Max));
	EXPECT_DOUBLE_EQ(Min.x, -0.5);
	EXPECT_DOUBLE_EQ(Max.x, 63.5);
	EXPECT_DOUBLE_EQ(Compound.GetChild(17)->LocalTransform.Translation.x, 17.0);

	Children[4].LocalTransform.Scale3D.x = 0.0;
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeCompound(Children).IsValid());
}

TEST(FPhysicsBodySetupTests, CachesOneGeometryIdentityPerAuthoredRevision)
{
	Durin::Testing::InitializeAssetSystemForTests();
	auto* Setup = Durin::NewObject<Durin::DBodySetup>();
	ASSERT_TRUE(Setup->SetCapsule(0.5, 1.5, {1.0, 2.0, 3.0}));
	Durin::FCollisionGeometryRef First;
	Durin::FCollisionGeometryRef Second;
	ASSERT_TRUE(Setup->BuildSimpleGeometry(First));
	ASSERT_TRUE(Setup->BuildSimpleGeometry(Second));
	EXPECT_EQ(First.GetIdentity(), Second.GetIdentity());
	ASSERT_EQ(First.GetChildCount(), 1u);
	EXPECT_EQ(First.GetChild(0)->LocalTransform.Translation, Durin::FVector3(1.0, 2.0, 3.0));
	ASSERT_TRUE(Setup->SetSphere(2.0));
	ASSERT_TRUE(Setup->BuildSimpleGeometry(Second));
	EXPECT_NE(First.GetIdentity(), Second.GetIdentity());
	Durin::MarkObjectHierarchyAsGarbage(Setup);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsNarrowphaseMatrixTests, ReachesEveryPrimitiveRaySweepAndOverlapCell)
{
	const std::array<Durin::FCollisionShape, 3> Shapes{
		Durin::FCollisionShape::MakeBox({0.75, 0.75, 0.75}),
		Durin::FCollisionShape::MakeSphere(0.75),
		Durin::FCollisionShape::MakeCapsule(0.5, 1.0)};
	for (const Durin::FCollisionShape& TargetShape : Shapes)
	{
		const Durin::FCollisionGeometryRef Target =
			Durin::FCollisionGeometryRef::MakePrimitive(TargetShape);
		Durin::FPhysicsQueryHit Hit;
		EXPECT_EQ(Durin::CollisionGeometry::Raycast(
			{-5.0, 0.0, 0.0}, {5.0, 0.0, 0.0}, Target, Durin::FTransform(),
			Durin::CollisionGeometry::ECollisionQueryAlgorithm::Production, Hit),
			Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
		for (const Durin::FCollisionShape& QueryShape : Shapes)
		{
			Durin::FTransform OverlapTransform;
			EXPECT_EQ(Durin::CollisionGeometry::Overlap(
				QueryShape, OverlapTransform, Target, Durin::FTransform(),
				Durin::CollisionGeometry::ECollisionQueryAlgorithm::Production, Hit),
				Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
			Durin::FTransform SweepTransform;
			SweepTransform.Translation = {-5.0, 0.0, 0.0};
			EXPECT_EQ(Durin::CollisionGeometry::Sweep(
				QueryShape, SweepTransform, {10.0, 0.0, 0.0}, Target, Durin::FTransform(),
				Durin::CollisionGeometry::ECollisionQueryAlgorithm::Production, Hit),
				Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
			EXPECT_GE(Hit.Time, 0.0);
			EXPECT_LE(Hit.Time, 1.0);
			EXPECT_NEAR(Durin::Math::Length(Hit.ImpactNormal), 1.0, 1.0e-8);
		}
	}
}

TEST(FPhysicsNarrowphaseMatrixTests, CompoundUsesStableChildOrderAndOneBodyResult)
{
	std::array<Durin::FCollisionGeometryChild, 2> Children{};
	Children[0].Shape = Durin::FCollisionShape::MakeSphere(0.5);
	Children[0].LocalTransform.Translation = {2.0, 0.0, 0.0};
	Children[1].Shape = Durin::FCollisionShape::MakeBox({0.5, 0.5, 0.5});
	Children[1].LocalTransform.Translation = {-2.0, 0.0, 0.0};
	Durin::FPhysicsBodyDesc Body;
	Body.SimpleGeometry = Durin::FCollisionGeometryRef::MakeCompound(Children);
	Durin::FPhysicsScene Scene;
	ASSERT_TRUE(Scene.AddBody(Body).IsValid());
	Durin::FPhysicsQueryHit Hit;
	ASSERT_TRUE(Scene.LineTraceSingle({-5.0, 0.0, 0.0}, {5.0, 0.0, 0.0}, {}, Hit));
	EXPECT_NEAR(Hit.Time, 0.25, 1.0e-12);
	std::vector<Durin::FPhysicsQueryHit> Hits;
	ASSERT_TRUE(Scene.OverlapMulti(
		Durin::FCollisionShape::MakeBox({3.0, 1.0, 1.0}), Durin::FTransform(), {}, Hits));
	EXPECT_EQ(Hits.size(), 1u);
}

namespace
{
	auto MakeStage1CubeHull() -> Durin::FCollisionGeometryRef
	{
		const std::array<Durin::FVector3, 8> Vertices{
			Durin::FVector3{-1.0, -1.0, -1.0}, Durin::FVector3{1.0, -1.0, -1.0},
			Durin::FVector3{-1.0, 1.0, -1.0}, Durin::FVector3{1.0, 1.0, -1.0},
			Durin::FVector3{-1.0, -1.0, 1.0}, Durin::FVector3{1.0, -1.0, 1.0},
			Durin::FVector3{-1.0, 1.0, 1.0}, Durin::FVector3{1.0, 1.0, 1.0}};
		const std::array<uint32, 36> Indices{
			0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5,
			0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6,
			0, 1, 5, 0, 5, 4, 2, 6, 7, 2, 7, 3};
		return Durin::FCollisionGeometryRef::MakeConvexHull(Vertices, Indices);
	}

	auto MakeStage1TrianglePlane() -> Durin::FCollisionGeometryRef
	{
		const std::array<Durin::FVector3, 4> Vertices{
			Durin::FVector3{0.0, -3.0, -3.0}, Durin::FVector3{0.0, 3.0, -3.0},
			Durin::FVector3{0.0, 3.0, 3.0}, Durin::FVector3{0.0, -3.0, 3.0}};
		const std::array<uint32, 6> Indices{0, 1, 2, 0, 2, 3};
		const std::array<uint32, 2> Ordinals{17, 42};
		return Durin::FCollisionGeometryRef::MakeTriangleMesh(Vertices, Indices, Ordinals);
	}
}

TEST(FPhysicsSceneTests, CompoundSweepRejectsExitingLeafBeforeChoosingTheBlockInEitherOrder)
{
	using namespace Durin;
	for (const bool bCompoundMoves : {true, false})
	for (const double OpposingOffset : {-0.75, -3.0})
	for (const bool bReverse : {false, true})
	{
		SCOPED_TRACE(::testing::Message() << bCompoundMoves << ", " << OpposingOffset << ", " << bReverse);
		FPhysicsScene Scene;
		auto Compound = MakeBoxBody({});
		std::array<FCollisionGeometryChild, 2> Leaves;
		Leaves[0].Shape = FCollisionShape::MakeBox(FVector3(0.5));
		Leaves[1].Geometry = MakeStage1CubeHull();
		Leaves[1].LocalTransform.Scale3D = FVector3(0.5);
		Leaves[0].LocalTransform.Translation.x = 0.75;
		Leaves[1].LocalTransform.Translation.x = OpposingOffset;
		if (bReverse) std::swap(Leaves[0], Leaves[1]);
		Compound.SimpleGeometry = FCollisionGeometryRef::MakeCompound(Leaves);
		const auto CompoundHandle = Scene.AddBody(Compound);
		const auto BoxHandle = Scene.AddBody(MakeBoxBody({}));
		const FVector3 Delta(bCompoundMoves ? 4.0 : -4.0, 0, 0);
		FPhysicsQueryHit Block;
		ASSERT_TRUE(Scene.SweepBody(bCompoundMoves ? CompoundHandle : BoxHandle, Delta, 0, nullptr, Block));
		EXPECT_EQ(Block.ActorHandle, bCompoundMoves ? BoxHandle : CompoundHandle);
		EXPECT_EQ(Block.bStartPenetrating, OpposingOffset == -0.75);
		EXPECT_NEAR(Block.Time, OpposingOffset == -0.75 ? 0.0 : 0.5, 1.e-7);
		EXPECT_LT(Math::Dot(Block.ImpactNormal, Delta), 0.0);
	}
}

TEST(FPhysicsSceneTests, CompoundHullMoveSweepsCookedAndAnalyticTargetsInPathOrder)
{
	using namespace Durin;
	FPhysicsScene Scene;
	FCollisionGeometryChild Child;
	Child.Geometry = MakeStage1CubeHull();
	Child.LocalTransform.Translation = {2, 0, 0};
	FPhysicsBodyDesc Source;
	Source.SimpleGeometry = FCollisionGeometryRef::MakeCompound(std::span(&Child, 1));
	Source.SimpleTransform.Translation = {-12, 0, 0};
	Source.bGenerateOverlapEvents = true;
	Source.Filter.Responses.fill(EPhysicsQueryResponse::Overlap);
	const auto Moving = Scene.AddBody(Source);
	auto Target = MakeBoxBody({5, 0, 0}, FVector3(1));
	Target.bGenerateOverlapEvents = true;
	const auto Box = Scene.AddBody(Target);
	Target.SimpleGeometry = MakeStage1CubeHull();
	Target.SimpleTransform.Translation = {-5, 0, 0};
	const auto Hull = Scene.AddBody(Target);
	Target.SimpleGeometry = MakeStage1TrianglePlane();
	Target.SimpleTransform.Translation = {};
	const auto Plane = Scene.AddBody(Target);
	std::vector<FPhysicsQueryHit> Hits;
	FPhysicsQueryHit Block;
	ASSERT_TRUE(Scene.SweepBody(Moving, {20, 0, 0}, 0, &Hits, Block));
	ASSERT_EQ(Hits.size(), 3u);
	EXPECT_EQ(Hits[0].ActorHandle, Hull);
	EXPECT_NEAR(Hits[0].Time, 0.15, 1.e-6);
	EXPECT_EQ(Hits[1].ActorHandle, Plane);
	EXPECT_NEAR(Hits[1].Time, 0.45, 1.e-6);
	EXPECT_NEAR(Hits[1].ImpactPoint.x, 0.0, 1.e-6);
	EXPECT_LE(std::abs(Hits[1].ImpactPoint.y), 1.0 + 1.e-6);
	EXPECT_LE(std::abs(Hits[1].ImpactPoint.z), 1.0 + 1.e-6);
	EXPECT_EQ(Hits[2].ActorHandle, Box);
	EXPECT_NEAR(Hits[2].Time, 0.65, 1.e-6);
	EXPECT_FALSE(Block.IsHit());
}

TEST(FPhysicsSceneTests, BodyOverlapsUsePublishedCompoundTransformsAndSimpleQueryPolicyInBothDirections)
{
	using namespace Durin;
	FPhysicsScene Scene;
	FPhysicsBodyDesc Compound;
	FCollisionGeometryChild Child;
	Child.Shape = FCollisionShape::MakeSphere(0.5);
	Child.LocalTransform.Translation = {3.0, 0.0, 0.0};
	Compound.SimpleGeometry = FCollisionGeometryRef::MakeCompound(std::span(&Child, 1));
	Compound.ComponentID = 1;
	Compound.bGenerateOverlapEvents = true;
	Compound.Filter.Responses.fill(EPhysicsQueryResponse::Overlap);
	const auto Trigger = Scene.AddBody(Compound);
	ASSERT_TRUE(Trigger.IsValid());

	FPhysicsBodyDesc Cooked;
	Cooked.ComplexGeometry = MakeStage1TrianglePlane();
	Cooked.ComplexTransform.Translation = {3.0, 0.0, 0.0};
	Cooked.ComponentID = 2;
	Cooked.bGenerateOverlapEvents = true;
	const auto Mesh = Scene.AddBody(Cooked);
	ASSERT_TRUE(Mesh.IsValid());
	EXPECT_TRUE(Scene.FindBodyOverlaps(Trigger).empty());
	EXPECT_TRUE(Scene.FindBodyOverlaps(Mesh).empty());
	Cooked.TracePolicy = EPhysicsCollisionTracePolicy::ComplexAsSimple;
	ASSERT_TRUE(Scene.UpdateBody(Mesh, Cooked));
	EXPECT_EQ(Scene.FindBodyOverlaps(Trigger), (std::vector<uint64>{2}));
	EXPECT_EQ(Scene.FindBodyOverlaps(Mesh), (std::vector<uint64>{1}));
	Cooked.ComplexTransform.Translation = {};
	ASSERT_TRUE(Scene.UpdateBody(Mesh, Cooked));
	EXPECT_TRUE(Scene.FindBodyOverlaps(Trigger).empty());
	EXPECT_TRUE(Scene.FindBodyOverlaps(Mesh).empty());
}

TEST(FPhysicsSceneTests, CookedOverlapTestsFaceAndEdgeAxesAndPreservesStrictTangency)
{
	using namespace Durin;
	using namespace CollisionGeometry;
	const auto Hull = MakeStage1CubeHull();
	auto Check = [&](const FTransform& A, const FTransform& B, ECollisionQueryStatus Expected) {
		EXPECT_EQ(OverlapGeometry(Hull, A, Hull, B), Expected);
		EXPECT_EQ(OverlapGeometry(Hull, B, Hull, A), Expected);
	};
	FTransform A, B;
	B.Scale3D = FVector3(0.2);
	Check(A, B, ECollisionQueryStatus::Hit);
	B.Scale3D = FVector3(1);
	B.Translation.x = 2;
	Check(A, B, ECollisionQueryStatus::Miss);
	B.Translation.x -= 0.001;
	Check(A, B, ECollisionQueryStatus::Hit);

	// Skew rods overlap on every face normal; only their long-edge cross axis separates them.
	A.Scale3D = B.Scale3D = {3, 0.1, 0.1};
	const FVector3 Axis = Math::NormalizeOr(FVector3(0, -1, 1), FVectorConstants::Up);
	B.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(55, Axis);
	B.Translation = Axis * 0.35;
	Check(A, B, ECollisionQueryStatus::Miss);
	B.Translation = Axis * 0.24;
	Check(A, B, ECollisionQueryStatus::Hit);
}

TEST(FPhysicsSceneTests, CookedMeshUsesTriangleSurfacesAndAssetHierarchy)
{
	using namespace Durin;
	using namespace CollisionGeometry;
	const auto Hull = MakeStage1CubeHull();
	const auto Plane = MakeStage1TrianglePlane();
	EXPECT_EQ(OverlapGeometry(Plane, {}, Plane, {}), ECollisionQueryStatus::Unsupported);
	FTransform MeshTransform;
	MeshTransform.Translation.x = 1;
	EXPECT_EQ(OverlapGeometry(Hull, {}, Plane, MeshTransform), ECollisionQueryStatus::Miss);
	MeshTransform.Translation.x = 0.75;
	EXPECT_EQ(OverlapGeometry(Plane, MeshTransform, Hull, {}), ECollisionQueryStatus::Hit);

	std::vector<FVector3> Vertices;
	std::vector<uint32> Indices;
	for (uint32 Index = 0; Index < 128; ++Index)
	{
		const double X = 10.0 * Index;
		Vertices.insert(Vertices.end(), {{X + 0.9, 1.2, 0}, {X + 1.2, 0.9, 0}, {X + 2, 2, 0}});
		Indices.insert(Indices.end(), {3 * Index, 3 * Index + 1, 3 * Index + 2});
	}
	const auto Mesh = FCollisionGeometryRef::BuildTriangleMesh(Vertices, Indices);
	ASSERT_GT(Mesh.GetNodeCount(), 1u);
	FCollisionGeometryCounters Work;
	// Bounds intersect the first triangle, but its diagonal edge excludes the cube.
	EXPECT_EQ(OverlapGeometry(Hull, {}, Mesh, {}, &Work), ECollisionQueryStatus::Miss);
	EXPECT_GT(Work.AssetNodeTests, 0u);
	EXPECT_GT(Work.FeatureTests, 0u);
	EXPECT_LT(Work.FeatureTests, 128u);
	FTransform Shift;
	Shift.Translation = {0.5, 0.5, 0};
	EXPECT_EQ(OverlapGeometry(Hull, Shift, Mesh, {}), ECollisionQueryStatus::Hit);
}

TEST(FPhysicsSceneTests, CookedCompoundChildUsesLocalTransformAndComplexAsSimpleInBothDirections)
{
	using namespace Durin;
	FPhysicsScene Scene;
	FCollisionGeometryChild Child;
	Child.Geometry = MakeStage1CubeHull();
	Child.LocalTransform.Translation = {0, 2, 0};
	Child.LocalTransform.Scale3D = {0.5, 1.5, 1};
	FPhysicsBodyDesc Trigger;
	Trigger.SimpleGeometry = FCollisionGeometryRef::MakeCompound(std::span(&Child, 1));
	Trigger.SimpleTransform.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(90, FVectorConstants::Up);
	Trigger.SimpleTransform.Translation = {12, 0, 0};
	Trigger.ComponentID = 1;
	Trigger.bGenerateOverlapEvents = true;
	Trigger.Filter.Responses.fill(EPhysicsQueryResponse::Overlap);
	const auto A = Scene.AddBody(Trigger);
	ASSERT_TRUE(A.IsValid());
	FPhysicsBodyDesc Target;
	Target.ComplexGeometry = MakeStage1TrianglePlane();
	Target.ComplexTransform.Translation = {10, 0, 0};
	Target.ComponentID = 2;
	Target.bGenerateOverlapEvents = true;
	const auto B = Scene.AddBody(Target);
	ASSERT_TRUE(B.IsValid());
	EXPECT_TRUE(Scene.FindBodyOverlaps(A).empty());
	Target.TracePolicy = EPhysicsCollisionTracePolicy::ComplexAsSimple;
	ASSERT_TRUE(Scene.UpdateBody(B, Target));
	EXPECT_EQ(Scene.FindBodyOverlaps(A), (std::vector<uint64>{2}));
	EXPECT_EQ(Scene.FindBodyOverlaps(B), (std::vector<uint64>{1}));
	Target.ComplexTransform.Translation.x = 12;
	ASSERT_TRUE(Scene.UpdateBody(B, Target));
	EXPECT_TRUE(Scene.FindBodyOverlaps(A).empty());
	EXPECT_TRUE(Scene.FindBodyOverlaps(B).empty());
}

TEST(FPhysicsWorldTests, CookedStaticMeshComponentsDispatchOverlapWhenEitherPartnerMoves)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	auto* HullAsset = NewObject<DStaticMesh>(World, "OverlapHullAsset");
	auto* MeshAsset = NewObject<DStaticMesh>(World, "OverlapSurfaceAsset");
	auto* HullSetup = NewObject<DBodySetup>(HullAsset, "BodySetup");
	auto* MeshSetup = NewObject<DBodySetup>(MeshAsset, "BodySetup");
	ASSERT_TRUE(HullAsset->SetBodySetup(HullSetup));
	ASSERT_TRUE(MeshAsset->SetBodySetup(MeshSetup));
	HullSetup->SetCollisionSourceMode(EBodySetupCollisionSourceMode::ConvexHullFromLOD0);
	MeshSetup->SetCollisionSourceMode(EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	MeshSetup->SetCollisionTraceMode(EBodySetupCollisionTraceMode::ComplexAsSimple);
	ASSERT_TRUE(HullSetup->InstallPhysicsMeshes(MakeStage1CubeHull(), {}));
	ASSERT_TRUE(MeshSetup->InstallPhysicsMeshes({}, MakeStage1TrianglePlane()));
	auto* Hull = World->SpawnActor<AStaticMeshActor>("HullOwner")->GetStaticMeshComponent();
	auto* Mesh = World->SpawnActor<AStaticMeshActor>("SurfaceOwner")->GetStaticMeshComponent();
	Hull->SetStaticMesh(HullAsset);
	Hull->SetCollisionProfileName(CollisionProfile::Trigger);
	Mesh->SetStaticMesh(MeshAsset);
	Mesh->SetWorldLocation({4, 0, 0});
	std::vector<bool> Events;
	Hull->OnComponentBeginOverlap.AddLambda([&](DPrimitiveComponent&, auto Other) {
		EXPECT_EQ(Other.ResolveObjectPtr(), Mesh);
		Events.push_back(true);
	});
	Hull->OnComponentEndOverlap.AddLambda([&](DPrimitiveComponent&, auto Other) {
		EXPECT_EQ(Other.ResolveObjectPtr(), Mesh);
		Events.push_back(false);
	});
	World->BeginPlay({});
	EXPECT_TRUE(Events.empty());
	Mesh->SetWorldLocation({});
	EXPECT_TRUE(Mesh->GetOverlappingComponents().contains(TObjectKey<DPrimitiveComponent>(Hull)));
	Hull->SetWorldLocation({5, 0, 0});
	EXPECT_TRUE(Mesh->GetOverlappingComponents().empty());
	Hull->SetWorldLocation({});
	Mesh->SetWorldLocation({4, 0, 0});
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_EQ(Events, (std::vector<bool>{true, false, true, false}));
	World->EndPlay();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsCollisionGeometryStage1Tests, ValidatesImmutableFeatureResourcesAndStableAccess)
{
	static_assert(sizeof(Durin::FCollisionGeometryRef) == 16);
	static_assert(sizeof(Durin::FCollisionGeometryTriangle) == 16);
	const Durin::FCollisionGeometryRef Hull = MakeStage1CubeHull();
	ASSERT_TRUE(Hull.IsValid());
	EXPECT_EQ(Hull.GetKind(), Durin::ECollisionGeometryKind::ConvexHull);
	EXPECT_EQ(Hull.GetChildCount(), 0u);
	EXPECT_EQ(Hull.GetVertexCount(), 8u);
	EXPECT_EQ(Hull.GetTriangleCount(), 12u);
	ASSERT_NE(Hull.GetTriangle(0), nullptr);
	EXPECT_EQ(Hull.GetTriangle(0)->SourceOrdinal, 0u);
	EXPECT_EQ(*Hull.GetVertex(7), Durin::FVector3(1.0));
	EXPECT_EQ(Hull.GetVertex(8), nullptr);
	EXPECT_EQ(Hull.GetTriangle(12), nullptr);
	Durin::FVector3 Minimum;
	Durin::FVector3 Maximum;
	ASSERT_TRUE(Hull.GetLocalBounds(Minimum, Maximum));
	EXPECT_EQ(Minimum, Durin::FVector3(-1.0));
	EXPECT_EQ(Maximum, Durin::FVector3(1.0));
	EXPECT_GT(Hull.GetIdentity(), 0u);
	EXPECT_GE(Hull.GetRetainedBytes(), 8u * sizeof(Durin::FVector3)
		+ 12u * sizeof(Durin::FCollisionGeometryTriangle));

	const Durin::FCollisionGeometryRef Mesh = MakeStage1TrianglePlane();
	ASSERT_TRUE(Mesh.IsValid());
	EXPECT_EQ(Mesh.GetKind(), Durin::ECollisionGeometryKind::TriangleMesh);
	ASSERT_NE(Mesh.GetTriangle(1), nullptr);
	EXPECT_EQ(Mesh.GetTriangle(0)->SourceOrdinal, 17u);
	EXPECT_EQ(Mesh.GetTriangle(1)->SourceOrdinal, 42u);
	EXPECT_NE(Hull.GetIdentity(), Mesh.GetIdentity());

	const Durin::FCollisionGeometryRef Primitive = Durin::FCollisionGeometryRef::MakePrimitive(
		Durin::FCollisionShape::MakeBox({0.5, 0.5, 0.5}));
	EXPECT_EQ(Primitive.GetKind(), Durin::ECollisionGeometryKind::Primitive);
	EXPECT_EQ(Primitive.GetRetainedBytes(), ExpectedPrimitiveRetainedBytes);
}

TEST(FPhysicsCollisionGeometryStage1Tests, RejectsMalformedFeatureResourcesTransactionally)
{
	const std::array<Durin::FVector3, 4> Tetra{
		Durin::FVector3{0.0, 0.0, 0.0}, Durin::FVector3{1.0, 0.0, 0.0},
		Durin::FVector3{0.0, 1.0, 0.0}, Durin::FVector3{0.0, 0.0, 1.0}};
	const std::array<uint32, 12> Closed{0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3};
	EXPECT_TRUE(Durin::FCollisionGeometryRef::MakeConvexHull(Tetra, Closed).IsValid());
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeConvexHull(Tetra,
		std::span(Closed).first(9)).IsValid());
	std::array<uint32, 12> Inconsistent = Closed;
	std::swap(Inconsistent[1], Inconsistent[2]);
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeConvexHull(Tetra, Inconsistent).IsValid());
	std::array<Durin::FVector3, 257> Oversized{};
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeConvexHull(Oversized, Closed).IsValid());
	std::array<Durin::FVector3, 3> Degenerate{
		Durin::FVector3{0.0}, Durin::FVector3{1.0, 0.0, 0.0}, Durin::FVector3{2.0, 0.0, 0.0}};
	const std::array<uint32, 3> Triangle{0, 1, 2};
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeTriangleMesh(Degenerate, Triangle).IsValid());
	Degenerate[2] = {0.0, 1.0, 0.0};
	const std::array<uint32, 1> WrongOrdinals{1};
	const std::array<uint32, 2> TooManyOrdinals{1, 2};
	EXPECT_TRUE(Durin::FCollisionGeometryRef::MakeTriangleMesh(
		Degenerate, Triangle, WrongOrdinals).IsValid());
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeTriangleMesh(
		Degenerate, Triangle, TooManyOrdinals).IsValid());
	Degenerate[0].x = std::numeric_limits<double>::infinity();
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeTriangleMesh(Degenerate, Triangle).IsValid());
}

TEST(FPhysicsCollisionGeometryStage1Tests, ReferenceMatrixCoversHullAndTriangleTargets)
{
	const std::array<Durin::FCollisionGeometryRef, 2> Targets{
		MakeStage1CubeHull(), MakeStage1TrianglePlane()};
	const std::array<Durin::FCollisionShape, 3> Queries{
		Durin::FCollisionShape::MakeBox({0.25, 0.25, 0.25}),
		Durin::FCollisionShape::MakeSphere(0.25),
		Durin::FCollisionShape::MakeCapsule(0.25, 0.5)};
	for (uint32 TargetIndex = 0; TargetIndex < Targets.size(); ++TargetIndex)
	{
		ASSERT_TRUE(Targets[TargetIndex].IsValid());
		for (const Durin::FCollisionShape& Query : Queries)
		{
			Durin::CollisionGeometry::FCollisionGeometryCounters Counters;
			Durin::FPhysicsQueryHit Hit;
			const Durin::FVector3 RayStart = TargetIndex == 0
				? Durin::FVector3{-3.0, 0.0, 0.0} : Durin::FVector3{-2.0, 0.0, 0.0};
			const Durin::FVector3 RayEnd = -RayStart;
			EXPECT_EQ(Durin::CollisionGeometry::Raycast(
				RayStart, RayEnd, Targets[TargetIndex], Durin::FTransform(),
				Durin::CollisionGeometry::ECollisionQueryAlgorithm::Reference, Hit, &Counters),
				Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
			EXPECT_NEAR(Hit.Time, TargetIndex == 0 ? 1.0 / 3.0 : 0.5, 1.0e-8);
			EXPECT_TRUE(Durin::Math::IsFinite(Hit.ImpactNormal));

			Durin::FTransform SweepTransform;
			SweepTransform.Translation = RayStart;
			EXPECT_EQ(Durin::CollisionGeometry::Sweep(
				Query, SweepTransform, RayEnd - RayStart, Targets[TargetIndex], Durin::FTransform(),
				Durin::CollisionGeometry::ECollisionQueryAlgorithm::Reference, Hit, &Counters),
				Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
			EXPECT_GT(Hit.Time, 0.0);
			EXPECT_LT(Hit.Time, 1.0);
			EXPECT_NEAR(Durin::Math::Length(Hit.ImpactNormal), 1.0, 1.0e-8);

			Durin::FTransform OverlapTransform;
			OverlapTransform.Translation = TargetIndex == 0
				? Durin::FVector3{-0.9, 0.0, 0.0} : Durin::FVector3{-0.1, 0.0, 0.0};
			EXPECT_EQ(Durin::CollisionGeometry::Overlap(
				Query, OverlapTransform, Targets[TargetIndex], Durin::FTransform(),
				Durin::CollisionGeometry::ECollisionQueryAlgorithm::Reference, Hit, &Counters),
				Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
			EXPECT_TRUE(Hit.bStartPenetrating);
			EXPECT_GT(Hit.PenetrationDepth, 0.0);
			EXPECT_GT(Counters.FeatureTests, 0u);
			EXPECT_EQ(Counters.Unsupported, 0u);
			EXPECT_EQ(Counters.NonConverged, 0u);
			EXPECT_FALSE(Counters.bOverflowed);
		}
	}
}

TEST(FPhysicsCollisionGeometryStage1Tests, AppliesRandomizedPositiveTransformsWithStableReferenceProductionParity)
{
	const Durin::FCollisionGeometryRef Target = MakeStage1CubeHull();
	std::mt19937_64 Random(0x5341474531ull);
	std::uniform_real_distribution<double> Position(-20.0, 20.0);
	std::uniform_real_distribution<double> Scale(0.25, 3.0);
	std::uniform_real_distribution<double> Angle(-180.0, 180.0);
	for (uint32 Iteration = 0; Iteration < 128; ++Iteration)
	{
		Durin::FTransform Transform;
		Transform.Translation = {Position(Random), Position(Random), Position(Random)};
		Transform.Scale3D = {Scale(Random), Scale(Random), Scale(Random)};
		Transform.Rotation = Durin::Math::MakeQuaternionFromAxisAngleDegrees(
			Angle(Random), Durin::Math::NormalizeOr(
				Durin::FVector3{Position(Random), Position(Random), Position(Random)},
				Durin::FVectorConstants::Up));
		const Durin::FVector3 Axis = Durin::Math::RotateVector(
			Transform.Rotation, Durin::FVectorConstants::Forward);
		const Durin::FVector3 Start = Transform.Translation - Axis * (Transform.Scale3D.x + 2.0);
		const Durin::FVector3 End = Transform.Translation + Axis * (Transform.Scale3D.x + 2.0);
		Durin::FPhysicsQueryHit Reference;
		Durin::FPhysicsQueryHit Production;
		ASSERT_EQ(Durin::CollisionGeometry::Raycast(Start, End, Target, Transform,
			Durin::CollisionGeometry::ECollisionQueryAlgorithm::Reference, Reference),
			Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
		ASSERT_EQ(Durin::CollisionGeometry::Raycast(Start, End, Target, Transform,
			Durin::CollisionGeometry::ECollisionQueryAlgorithm::Production, Production),
			Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
		EXPECT_DOUBLE_EQ(Reference.Time, Production.Time);
		EXPECT_EQ(Reference.ImpactNormal, Production.ImpactNormal);
		EXPECT_TRUE(Durin::Math::IsFinite(Reference.Location));
	}
}

TEST(FPhysicsCollisionGeometryStage2Tests, BuildsDeterministicHullAndMeshTopology)
{
	static_assert(sizeof(Durin::FCollisionGeometryNode) == 32);
	static_assert(sizeof(Durin::FCollisionHullPlane) == 16);
	static_assert(sizeof(Durin::FCollisionHullHalfEdge) == 16);
	static_assert(sizeof(Durin::FCollisionHullFace) == 16);
	std::array<Durin::FVector3, 10> Points{
		Durin::FVector3{-1.0, -1.0, -1.0}, Durin::FVector3{1.0, -1.0, -1.0},
		Durin::FVector3{-1.0, 1.0, -1.0}, Durin::FVector3{1.0, 1.0, -1.0},
		Durin::FVector3{-1.0, -1.0, 1.0}, Durin::FVector3{1.0, -1.0, 1.0},
		Durin::FVector3{-1.0, 1.0, 1.0}, Durin::FVector3{1.0, 1.0, 1.0},
		Durin::FVector3{0.0, 0.0, 0.0}, Durin::FVector3{1.0, 1.0, 1.0}};
	Durin::FCollisionGeometryBuildDiagnostics FirstFacts;
	const Durin::FCollisionGeometryRef First =
		Durin::FCollisionGeometryRef::BuildConvexHull(Points, &FirstFacts);
	ASSERT_TRUE(First.IsValid());
	EXPECT_EQ(FirstFacts.Status, Durin::ECollisionGeometryBuildStatus::Success);
	EXPECT_EQ(FirstFacts.RetainedVertices, 8u);
	EXPECT_EQ(First.GetVertexCount(), 8u);
	EXPECT_EQ(First.GetTriangleCount(), 12u);
	EXPECT_EQ(First.GetHullPlaneCount(), 12u);
	EXPECT_EQ(First.GetHullFaceCount(), 12u);
	EXPECT_EQ(First.GetHullHalfEdgeCount(), 36u);
	for (uint32 EdgeIndex = 0; EdgeIndex < First.GetHullHalfEdgeCount(); ++EdgeIndex)
	{
		const Durin::FCollisionHullHalfEdge* Edge = First.GetHullHalfEdge(EdgeIndex);
		ASSERT_NE(Edge, nullptr);
		ASSERT_LT(Edge->Twin, First.GetHullHalfEdgeCount());
		EXPECT_EQ(First.GetHullHalfEdge(Edge->Twin)->Twin, EdgeIndex);
		EXPECT_LT(Edge->Next, First.GetHullHalfEdgeCount());
		EXPECT_LT(Edge->Face, First.GetHullFaceCount());
	}
	std::reverse(Points.begin(), Points.end());
	Durin::FCollisionGeometryBuildDiagnostics SecondFacts;
	const Durin::FCollisionGeometryRef Second =
		Durin::FCollisionGeometryRef::BuildConvexHull(Points, &SecondFacts);
	ASSERT_TRUE(Second.IsValid());
	ASSERT_EQ(First.GetVertexCount(), Second.GetVertexCount());
	ASSERT_EQ(First.GetTriangleCount(), Second.GetTriangleCount());
	for (uint32 Index = 0; Index < First.GetVertexCount(); ++Index)
		EXPECT_EQ(*First.GetVertex(Index), *Second.GetVertex(Index));
	for (uint32 Index = 0; Index < First.GetTriangleCount(); ++Index)
	{
		ASSERT_NE(First.GetTriangle(Index), nullptr);
		ASSERT_NE(Second.GetTriangle(Index), nullptr);
		EXPECT_EQ(First.GetTriangle(Index)->First, Second.GetTriangle(Index)->First);
		EXPECT_EQ(First.GetTriangle(Index)->Second, Second.GetTriangle(Index)->Second);
		EXPECT_EQ(First.GetTriangle(Index)->Third, Second.GetTriangle(Index)->Third);
	}

	const std::array<Durin::FVector3, 4> MeshVertices{
		Durin::FVector3{0.0, 0.0, 0.0}, Durin::FVector3{1.0, 0.0, 0.0},
		Durin::FVector3{0.0, 1.0, 0.0}, Durin::FVector3{2.0, 0.0, 0.0}};
	const std::array<uint32, 12> DirtyIndices{
		0, 1, 2, 2, 1, 0, 0, 1, 3, 0, 0, 1};
	Durin::FCollisionGeometryBuildDiagnostics MeshFacts;
	const Durin::FCollisionGeometryRef Mesh = Durin::FCollisionGeometryRef::BuildTriangleMesh(
		MeshVertices, DirtyIndices, &MeshFacts);
	ASSERT_TRUE(Mesh.IsValid());
	EXPECT_EQ(MeshFacts.SourceTriangles, 4u);
	EXPECT_EQ(MeshFacts.RetainedTriangles, 1u);
	EXPECT_EQ(MeshFacts.RemovedTriangles, 3u);
	EXPECT_EQ(Mesh.GetTriangle(0)->SourceOrdinal, 0u);
	EXPECT_EQ(Mesh.GetNodeCount(), 1u);
	EXPECT_TRUE(Mesh.GetNode(0)->IsLeaf());
	EXPECT_EQ(Mesh.GetNode(0)->GetLeafCount(), 1u);
	EXPECT_GE(MeshFacts.EstimatedPeakBytes, MeshFacts.RetainedBytes);
	Durin::FCollisionGeometryBuildDiagnostics RepeatFacts;
	const Durin::FCollisionGeometryRef Repeat = Durin::FCollisionGeometryRef::BuildTriangleMesh(
		MeshVertices, DirtyIndices, &RepeatFacts);
	ASSERT_TRUE(Repeat.IsValid());
	ASSERT_EQ(Mesh.GetNodeCount(), Repeat.GetNodeCount());
	ASSERT_EQ(Mesh.GetLeafTriangleCount(), Repeat.GetLeafTriangleCount());
	for (uint32 Index = 0; Index < Mesh.GetNodeCount(); ++Index)
	{
		EXPECT_EQ(Mesh.GetNode(Index)->Minimum, Repeat.GetNode(Index)->Minimum);
		EXPECT_EQ(Mesh.GetNode(Index)->Maximum, Repeat.GetNode(Index)->Maximum);
		EXPECT_EQ(Mesh.GetNode(Index)->First, Repeat.GetNode(Index)->First);
		EXPECT_EQ(Mesh.GetNode(Index)->CountOrSecond, Repeat.GetNode(Index)->CountOrSecond);
	}
	for (uint32 Index = 0; Index < Mesh.GetLeafTriangleCount(); ++Index)
		EXPECT_EQ(Mesh.GetLeafTriangle(Index), Repeat.GetLeafTriangle(Index));
}

TEST(FPhysicsCollisionGeometryStage2Tests, PublishesCookedArraysWithoutTransfersAndRetainsLifetime)
{
	const std::array<Durin::FVector3, 4> Vertices{
		Durin::FVector3{0.0, 0.0, 0.0}, Durin::FVector3{1.0, 0.0, 0.0},
		Durin::FVector3{0.0, 1.0, 0.0}, Durin::FVector3{0.0, 0.0, 1.0}};
	const std::array<uint32, 6> Indices{0, 1, 2, 0, 2, 3};
	for (bool bHull : {false, true})
	{
		Durin::FCollisionGeometryBuildDiagnostics Facts;
		auto Cooked = bHull ? Durin::FCollisionCookedData::BuildConvexHull(Vertices, &Facts)
			: Durin::FCollisionCookedData::BuildTriangleMesh(Vertices, Indices, &Facts);
		ASSERT_TRUE(Cooked);
		ASSERT_EQ(Facts.Status, Durin::ECollisionGeometryBuildStatus::Success);
		const auto VertexBlock = Cooked.GetVertices();
		const auto TriangleBlock = Cooked.GetTriangles();
		ASSERT_TRUE(VertexBlock.GetNativeView<Durin::FVector3>());
		ASSERT_TRUE(TriangleBlock.GetNativeView<Durin::FCollisionGeometryTriangle>());
		const auto First = Durin::FCollisionGeometryRef::MakeCooked(Cooked);
		const auto Second = Durin::FCollisionGeometryRef::MakeCooked(Cooked);
		ASSERT_TRUE(First);
		ASSERT_TRUE(Second);
		EXPECT_NE(First.GetIdentity(), Second.GetIdentity());
		EXPECT_EQ(First.GetVertex(0), VertexBlock.GetNativeView<Durin::FVector3>()->data());
		EXPECT_EQ(First.GetTriangle(0), TriangleBlock.GetNativeView<Durin::FCollisionGeometryTriangle>()->data());
		EXPECT_EQ(First.GetVertex(0), Second.GetVertex(0));
		if (bHull)
		{
			EXPECT_EQ(First.GetHullPlane(0), Cooked.GetHullPlanes().GetNativeView<Durin::FCollisionHullPlane>()->data());
			EXPECT_EQ(First.GetHullHalfEdge(0), Cooked.GetHullHalfEdges().GetNativeView<Durin::FCollisionHullHalfEdge>()->data());
			EXPECT_EQ(First.GetHullFace(0), Cooked.GetHullFaces().GetNativeView<Durin::FCollisionHullFace>()->data());
		}
		else
		{
			EXPECT_EQ(First.GetNode(0), Cooked.GetNodes().GetNativeView<Durin::FCollisionGeometryNode>()->data());
			EXPECT_EQ(First.GetLeafTriangle(0), Cooked.GetLeafTriangles().GetNativeView<uint32>()->front());
		}
		Cooked = {};
		EXPECT_EQ(*Second.GetVertex(0), VertexBlock.GetNativeView<Durin::FVector3>()->front());
		Durin::FPhysicsQueryHit Hit;
		EXPECT_EQ(Durin::CollisionGeometry::Raycast({0.2, 0.2, 2.0}, {0.2, 0.2, -1.0}, Second,
			Durin::FTransform(), Durin::CollisionGeometry::ECollisionQueryAlgorithm::Production, Hit),
			Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
	}
}

TEST(FPhysicsCollisionGeometryStage2Tests, ValidatesSerializedBlocksAndConvertsOnlyAtAssembly)
{
	using namespace Durin;
	const std::array<FVector3, 4> Vertices{FVector3{0.0}, FVector3{1.0, 0.0, 0.0},
		FVector3{0.0, 1.0, 0.0}, FVector3{0.0, 0.0, 1.0}};
	const std::array<uint32, 6> Indices{0, 1, 2, 0, 2, 3};
	for (bool bHull : {false, true})
	{
		const auto Cooked = bHull ? FCollisionCookedData::BuildConvexHull(Vertices)
			: FCollisionCookedData::BuildTriangleMesh(Vertices, Indices);
		ASSERT_TRUE(Cooked);
		auto Native = Cooked.GetBlocks();
		ASSERT_TRUE(FCollisionCookedData::ValidateBlocks(Native));
		const auto Adopted = FCollisionCookedData::FromBlocks(Native);
		ASSERT_TRUE(Adopted);
		EXPECT_TRUE(Adopted.GetVertices().SharesStorageWith(Native.Vertices));
		EXPECT_TRUE(Adopted.GetTriangles().SharesStorageWith(Native.Triangles));
		auto Raw = Native;
		Raw.Vertices = FSharedByteBuffer::Copy(Native.Vertices.GetBytes());
		Raw.Triangles = FSharedByteBuffer::Copy(Native.Triangles.GetBytes());
		Raw.Nodes = FSharedByteBuffer::Copy(Native.Nodes.GetBytes());
		Raw.LeafTriangles = FSharedByteBuffer::Copy(Native.LeafTriangles.GetBytes());
		Raw.HullPlanes = FSharedByteBuffer::Copy(Native.HullPlanes.GetBytes());
		Raw.HullHalfEdges = FSharedByteBuffer::Copy(Native.HullHalfEdges.GetBytes());
		Raw.HullFaces = FSharedByteBuffer::Copy(Native.HullFaces.GetBytes());
		EXPECT_FALSE(Raw.Vertices.GetNativeView<FVector3>());
		ASSERT_TRUE(FCollisionCookedData::ValidateBlocks(Raw));
		EXPECT_FALSE(Raw.Vertices.GetNativeView<FVector3>());
		const auto Converted = FCollisionCookedData::FromBlocks(Raw);
		ASSERT_TRUE(Converted);
		const auto Published = FCollisionGeometryRef::MakeCooked(Converted);
		ASSERT_TRUE(Published);
		ASSERT_TRUE(Converted.GetVertices().GetNativeView<FVector3>());
		EXPECT_EQ(Converted.GetVertices().size(), Native.Vertices.size());
		EXPECT_TRUE(std::ranges::equal(Converted.GetVertices().GetBytes(), Native.Vertices.GetBytes()));
		ASSERT_TRUE(Converted.GetTriangles().GetNativeView<FCollisionGeometryTriangle>());
		EXPECT_EQ(Converted.GetTriangles().size(), Native.Triangles.size());
		EXPECT_TRUE(std::ranges::equal(Converted.GetTriangles().GetBytes(), Native.Triangles.GetBytes()));
		ASSERT_TRUE(Converted.GetNodes().GetNativeView<FCollisionGeometryNode>());
		EXPECT_EQ(Converted.GetNodes().size(), Native.Nodes.size());
		EXPECT_TRUE(std::ranges::equal(Converted.GetNodes().GetBytes(), Native.Nodes.GetBytes()));
		ASSERT_TRUE(Converted.GetLeafTriangles().GetNativeView<uint32>());
		EXPECT_EQ(Converted.GetLeafTriangles().size(), Native.LeafTriangles.size());
		EXPECT_TRUE(std::ranges::equal(Converted.GetLeafTriangles().GetBytes(), Native.LeafTriangles.GetBytes()));
		ASSERT_TRUE(Converted.GetHullPlanes().GetNativeView<FCollisionHullPlane>());
		EXPECT_EQ(Converted.GetHullPlanes().size(), Native.HullPlanes.size());
		EXPECT_TRUE(std::ranges::equal(Converted.GetHullPlanes().GetBytes(), Native.HullPlanes.GetBytes()));
		ASSERT_TRUE(Converted.GetHullHalfEdges().GetNativeView<FCollisionHullHalfEdge>());
		EXPECT_EQ(Converted.GetHullHalfEdges().size(), Native.HullHalfEdges.size());
		EXPECT_TRUE(std::ranges::equal(Converted.GetHullHalfEdges().GetBytes(), Native.HullHalfEdges.GetBytes()));
		ASSERT_TRUE(Converted.GetHullFaces().GetNativeView<FCollisionHullFace>());
		EXPECT_EQ(Converted.GetHullFaces().size(), Native.HullFaces.size());
		EXPECT_TRUE(std::ranges::equal(Converted.GetHullFaces().GetBytes(), Native.HullFaces.GetBytes()));
		EXPECT_EQ(Published.GetVertex(0), Converted.GetVertices().GetNativeView<FVector3>()->data());
		EXPECT_NE(Published.GetVertex(0), Native.Vertices.GetNativeView<FVector3>()->data());
		EXPECT_FALSE(FCollisionCookedData::ValidateBlocks(Raw, [] { return true; }));
		EXPECT_FALSE(FCollisionCookedData::FromBlocks(Raw, [] { return true; }));
		EXPECT_FALSE(FCollisionCookedData::FromBlocks(Native, [] { return true; }));
	}
}

TEST(FPhysicsCollisionGeometryStage2Tests, RejectsMalformedArrayBoundsAndHullTopology)
{
	using namespace Durin;
	const std::array<FVector3, 4> Vertices{FVector3{0.0}, FVector3{1.0, 0.0, 0.0},
		FVector3{0.0, 1.0, 0.0}, FVector3{0.0, 0.0, 1.0}};
	const auto Hull = FCollisionCookedData::BuildConvexHull(Vertices);
	ASSERT_TRUE(Hull);
	const auto Good = Hull.GetBlocks();
	auto Reject = [&](const FCollisionCookedBlocks& Bad) {
		EXPECT_FALSE(FCollisionCookedData::ValidateBlocks(Bad));
		EXPECT_FALSE(FCollisionCookedData::FromBlocks(Bad));
	};
	auto Mutate = []<typename T>(const FSharedByteBuffer& Block, auto Change) {
		const auto View = *Block.GetNativeView<T>();
		std::vector<T> Values(View.begin(), View.end());
		Change(Values);
		return FSharedByteBuffer::TakeNative(std::move(Values));
	};
	auto Bad = Good; Bad.LocalMin.x -= 1.0; Reject(Bad);
	Bad = Good; Bad.Kind = ECollisionGeometryKind::Compound; Reject(Bad);
	Bad = Good; Bad.Vertices = Bad.Vertices.MakeView(1, Bad.Vertices.size() - 1); Reject(Bad);
	Bad = Good; Bad.HullFaces = {}; Reject(Bad);
	Bad = Good; Bad.Nodes = FSharedByteBuffer::TakeNative(std::vector<FCollisionGeometryNode>(1)); Reject(Bad);
	Bad = Good; Bad.Vertices = Mutate.template operator()<FVector3>(Bad.Vertices,
		[](auto& Values) { Values[0].x = std::numeric_limits<double>::quiet_NaN(); }); Reject(Bad);
	Bad = Good; Bad.Triangles = Mutate.template operator()<FCollisionGeometryTriangle>(Bad.Triangles,
		[](auto& Values) { Values[0].First = 999; }); Reject(Bad);
	Bad = Good; Bad.HullPlanes = Mutate.template operator()<FCollisionHullPlane>(Bad.HullPlanes,
		[](auto& Values) { Values[0].Distance += 1.0f; }); Reject(Bad);
	for (uint32 Field = 0; Field < 4; ++Field)
	{
		Bad = Good; Bad.HullHalfEdges = Mutate.template operator()<FCollisionHullHalfEdge>(Bad.HullHalfEdges,
			[Field](auto& Values) {
				auto& Edge = Values[0];
				if (Field == 0) Edge.Origin = 999;
				if (Field == 1) Edge.Twin = 0;
				if (Field == 2) Edge.Next = 0;
				if (Field == 3) Edge.Face = 999;
			}); Reject(Bad);
		Bad = Good; Bad.HullFaces = Mutate.template operator()<FCollisionHullFace>(Bad.HullFaces,
			[Field](auto& Values) {
				auto& Face = Values[0];
				if (Field == 0) Face.FirstEdge = 999;
				if (Field == 1) Face.EdgeCount = 999;
				if (Field == 2) ++Face.SourceOrdinal;
				if (Field == 3) Face.Reserved = 1;
			}); Reject(Bad);
	}
}

TEST(FPhysicsCollisionGeometryStage2Tests, RejectsMalformedBvhAndEnforcesDepthLimit)
{
	using namespace Durin;
	const std::array<FVector3, 3> Vertices{FVector3{0.0}, FVector3{1.0, 0.0, 0.0}, FVector3{0.0, 1.0, 0.0}};
	const std::array<uint32, 3> Indices{0, 1, 2};
	const auto Cooked = FCollisionCookedData::BuildTriangleMesh(Vertices, Indices);
	ASSERT_TRUE(Cooked);
	auto MakeDeep = [&](uint32 Depth) {
		auto Blocks = Cooked.GetBlocks();
		std::vector<FCollisionGeometryTriangle> Triangles(Depth + 1, {0, 1, 2, 0});
		std::vector<FCollisionGeometryNode> Nodes(Depth * 2 + 1);
		std::vector<uint32> Leaves(Depth + 1);
		for (uint32 Index = 0; Index < Nodes.size(); ++Index)
		{
			Nodes[Index].Minimum = {0.0f, 0.0f, 0.0f};
			Nodes[Index].Maximum = {1.0f, 1.0f, 0.0f};
			Nodes[Index].First = Index < Depth ? Depth + Index : Index - Depth;
			Nodes[Index].CountOrSecond = Index < Depth
				? (Index + 1 < Depth ? Index + 1 : Depth * 2) : 0x80000001u;
		}
		for (uint32 Index = 0; Index < Leaves.size(); ++Index) Leaves[Index] = Index;
		Blocks.Triangles = FSharedByteBuffer::TakeNative(std::move(Triangles));
		Blocks.Nodes = FSharedByteBuffer::TakeNative(std::move(Nodes));
		Blocks.LeafTriangles = FSharedByteBuffer::TakeNative(std::move(Leaves));
		return Blocks;
	};
	EXPECT_TRUE(FCollisionCookedData::ValidateBlocks(MakeDeep(64)));
	EXPECT_FALSE(FCollisionCookedData::ValidateBlocks(MakeDeep(65)));
	for (uint32 Fault = 0; Fault < 6; ++Fault)
	{
		auto Bad = MakeDeep(2);
		const auto View = *Bad.Nodes.GetNativeView<FCollisionGeometryNode>();
		std::vector<FCollisionGeometryNode> Nodes(View.begin(), View.end());
		if (Fault == 0) Nodes[0].First = 0;
		if (Fault == 1) Nodes[0].CountOrSecond = 999;
		if (Fault == 2) Nodes[0].Maximum.x = 0.5f;
		if (Fault == 3) Nodes[2].First = 999;
		if (Fault == 4) Nodes[2].CountOrSecond = 0x80000009u;
		if (Fault == 5) Nodes[2].Minimum.x = std::numeric_limits<float>::quiet_NaN();
		Bad.Nodes = FSharedByteBuffer::TakeNative(std::move(Nodes));
		EXPECT_FALSE(FCollisionCookedData::ValidateBlocks(Bad));
	}
	auto Bad = MakeDeep(2);
	Bad.LeafTriangles = FSharedByteBuffer::TakeNative(std::vector<uint32>{0, 0, 1});
	EXPECT_FALSE(FCollisionCookedData::ValidateBlocks(Bad));
}

TEST(FPhysicsCollisionGeometryStage2Tests, CancelsCookingAndPublicationTransactionally)
{
	const std::array<Durin::FVector3, 4> Vertices{
		Durin::FVector3{0.0, 0.0, 0.0}, Durin::FVector3{1.0, 0.0, 0.0},
		Durin::FVector3{0.0, 1.0, 0.0}, Durin::FVector3{0.0, 0.0, 1.0}};
	const std::array<uint32, 3> Indices{0, 1, 2};
	for (bool bHull : {false, true})
	{
		Durin::FCollisionGeometryBuildDiagnostics Facts;
		auto Cooked = bHull ? Durin::FCollisionCookedData::BuildConvexHull(Vertices, &Facts, [] { return true; })
			: Durin::FCollisionCookedData::BuildTriangleMesh(Vertices, Indices, &Facts, [] { return true; });
		EXPECT_FALSE(Cooked);
		EXPECT_EQ(Facts.Status, Durin::ECollisionGeometryBuildStatus::Cancelled);
		Cooked = bHull ? Durin::FCollisionCookedData::BuildConvexHull(Vertices, &Facts)
			: Durin::FCollisionCookedData::BuildTriangleMesh(Vertices, Indices, &Facts);
		ASSERT_TRUE(Cooked);
		int Checks = 0;
		EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeCooked(Cooked, [&] { return ++Checks == 2; }));
		EXPECT_EQ(Checks, 2);
		EXPECT_TRUE(Durin::FCollisionGeometryRef::MakeCooked(Cooked));
	}
	EXPECT_FALSE(Durin::FCollisionGeometryRef::MakeCooked({}));
}

TEST(FPhysicsCollisionGeometryStage2Tests, ReportsTransactionalBuilderFailures)
{
	Durin::FCollisionGeometryBuildDiagnostics Facts;
	const std::array<Durin::FVector3, 3> Collinear{
		Durin::FVector3{0.0}, Durin::FVector3{1.0, 0.0, 0.0}, Durin::FVector3{2.0, 0.0, 0.0}};
	EXPECT_FALSE(Durin::FCollisionGeometryRef::BuildConvexHull(Collinear, &Facts).IsValid());
	EXPECT_EQ(Facts.Status, Durin::ECollisionGeometryBuildStatus::InvalidInput);
	std::array<Durin::FVector3, 257> Oversized{};
	EXPECT_FALSE(Durin::FCollisionGeometryRef::BuildConvexHull(Oversized, &Facts).IsValid());
	EXPECT_EQ(Facts.Status, Durin::ECollisionGeometryBuildStatus::LimitExceeded);
	const std::array<uint32, 3> Triangle{0, 1, 2};
	EXPECT_FALSE(Durin::FCollisionGeometryRef::BuildTriangleMesh(Collinear, Triangle, &Facts).IsValid());
	EXPECT_EQ(Facts.Status, Durin::ECollisionGeometryBuildStatus::EmptyAfterCleanup);
	const std::array<uint32, 3> Invalid{0, 1, 99};
	EXPECT_FALSE(Durin::FCollisionGeometryRef::BuildTriangleMesh(Collinear, Invalid, &Facts).IsValid());
	EXPECT_EQ(Facts.Status, Durin::ECollisionGeometryBuildStatus::InvalidInput);
}

TEST(FPhysicsCollisionGeometryStage2Tests, ProductionSweepAndOverlapMatchReferenceWithoutFallback)
{
	const std::array<Durin::FVector3, 4> Vertices{
		Durin::FVector3{0.0, -3.0, -3.0}, Durin::FVector3{0.0, 3.0, -3.0},
		Durin::FVector3{0.0, 3.0, 3.0}, Durin::FVector3{0.0, -3.0, 3.0}};
	const std::array<uint32, 6> Indices{0, 1, 2, 0, 2, 3};
	const Durin::FCollisionGeometryRef Mesh =
		Durin::FCollisionGeometryRef::BuildTriangleMesh(Vertices, Indices);
	ASSERT_TRUE(Mesh.IsValid());
	const std::array<Durin::FCollisionShape, 3> Queries{
		Durin::FCollisionShape::MakeBox({0.25, 0.25, 0.25}),
		Durin::FCollisionShape::MakeSphere(0.25),
		Durin::FCollisionShape::MakeCapsule(0.25, 0.5)};
	for (const Durin::FCollisionShape& Query : Queries)
	{
		Durin::FTransform Start;
		Start.Translation = {-2.0, 0.0, 0.0};
		Durin::FPhysicsQueryHit Reference;
		Durin::FPhysicsQueryHit Production;
		Durin::CollisionGeometry::FCollisionGeometryCounters Work;
		ASSERT_EQ(Durin::CollisionGeometry::Sweep(Query, Start, {4.0, 0.0, 0.0},
			Mesh, Durin::FTransform(), Durin::CollisionGeometry::ECollisionQueryAlgorithm::Reference,
			Reference), Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
		ASSERT_EQ(Durin::CollisionGeometry::Sweep(Query, Start, {4.0, 0.0, 0.0},
			Mesh, Durin::FTransform(), Durin::CollisionGeometry::ECollisionQueryAlgorithm::Production,
			Production, &Work), Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
		EXPECT_NEAR(Reference.Time, Production.Time, 1.0e-10);
		EXPECT_EQ(Work.ReferenceFallbacks, 0u);
		EXPECT_GT(Work.AssetNodeTests, 0u);
		Start.Translation = {-0.1, 0.0, 0.0};
		ASSERT_EQ(Durin::CollisionGeometry::Overlap(Query, Start, Mesh, Durin::FTransform(),
			Durin::CollisionGeometry::ECollisionQueryAlgorithm::Reference, Reference),
			Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
		ASSERT_EQ(Durin::CollisionGeometry::Overlap(Query, Start, Mesh, Durin::FTransform(),
			Durin::CollisionGeometry::ECollisionQueryAlgorithm::Production, Production, &Work),
			Durin::CollisionGeometry::ECollisionQueryStatus::Hit);
		EXPECT_NEAR(Reference.PenetrationDepth, Production.PenetrationDepth, 1.0e-10);
	}
}

TEST(FPhysicsWorldTests, QualifiedBoxUsesGeometryNotificationsAndRenderPublicationPreservesBody)
{
	using namespace Durin;
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	auto* World = CreatePhysicsWorld();
	FPackagePath Path;
	const std::array Mounts{FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Test,
		.Root = Testing::GetTestWorkDirectory() / "PhysicsBox", .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture MountFixture(Mounts);
	ASSERT_TRUE(MountFixture.IsValid()) << MountFixture.GetError();
	ASSERT_TRUE(FPackagePath::TryCreate("/Engine/Models/BoxPhysicsNotification", Path));
	DStaticMesh* Mesh = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Mesh));
	auto* Actor = World->SpawnActor<AStaticMeshActor>("DeferredBoxOwner");
	auto* Component = Actor->GetStaticMeshComponent();
	Component->SetStaticMesh(Mesh);
	EXPECT_FALSE(Component->GetPhysicsActorHandle().IsValid());
	FMeshDescription Source;
	Source.PolygonGroups.push_back({"Default", 0, "Default"});
	auto& Section = Source.Sections.emplace_back();
	Section.Name = "Tetrahedron";
	Section.Positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	Section.Indices = {0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3};
	ASSERT_TRUE(FStaticMeshTestAccess::Build(Mesh, std::move(Source)));
	ASSERT_NE(Mesh->GetBodySetup(), nullptr);
	ASSERT_TRUE(Component->GetPhysicsActorHandle().IsValid());
	const auto Body = Component->GetPhysicsActorHandle();
	const auto BodyRevision = Mesh->GetBodySetup()->GetRevision();
	auto Render = BuildStaticMeshRenderData({.Settings = MakeStaticMeshBuildSettings(Mesh->GetMaterialSlots(), Mesh->GetNormalizedSize()), .Source = Mesh->GetSource()});
	ASSERT_TRUE(Render);
	ASSERT_TRUE(PublishStaticMeshRenderData(*Mesh, std::move(*Render)));
	EXPECT_EQ(Component->GetPhysicsActorHandle(), Body);
	EXPECT_TRUE(World->GetPhysicsScene().ContainsBody(Body));
	EXPECT_EQ(Mesh->GetBodySetup()->GetRevision(), BodyRevision);

	auto* Package = Mesh->GetPackage();
	Package->ClearDirty();
	Mesh->SetLODForCollision(1);
	auto* Proxy = DStaticMesh::CreateDebugTriangle();
	ASSERT_NE(Proxy, nullptr);
	ASSERT_TRUE(Mesh->SetComplexCollisionMesh(Proxy));
	auto* Replacement = NewObject<DBodySetup>(Mesh, "ReplacementCollision");
	ASSERT_TRUE(Replacement->SetSphere(1.0));
	ASSERT_TRUE(Mesh->SetBodySetup(Replacement));
	EXPECT_EQ(Mesh->GetBodySetup(), Replacement);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(Component->GetPhysicsActorHandle().IsValid());

	Mesh->Modify();
	ASSERT_TRUE(Mesh->SetComplexCollisionMesh(nullptr));
	EXPECT_TRUE(Package->IsDirty());
	MarkObjectHierarchyAsGarbage(Proxy);
	MarkObjectHierarchyAsGarbage(World);
	MarkObjectHierarchyAsGarbage(Mesh->GetPackage());
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsSimpleComplexTests, RoutesAllQueriesAndUnionsBoundsAcrossRepresentations)
{
	using namespace Durin;
	FPhysicsScene Scene;
	auto Body = MakeBoxBody({0, 0, 0});
	Body.ComplexGeometry = MakeStage1CubeHull();
	Body.ComplexTransform.Translation = {0, 8, 0};
	const auto Handle = Scene.AddBody(Body);
	ASSERT_TRUE(Handle.IsValid());
	const auto Query = FCollisionShape::MakeSphere(0.1);
	for (const auto Execution : {EPhysicsSceneQueryExecutionPolicy::Reference, EPhysicsSceneQueryExecutionPolicy::Production, EPhysicsSceneQueryExecutionPolicy::Compare})
	{
		ASSERT_TRUE(Scene.SetQueryExecutionPolicy(Execution));
		for (const auto Complexity : {EPhysicsQueryComplexity::Simple, EPhysicsQueryComplexity::Complex})
		{
			FPhysicsQueryFilter Filter;
			Filter.Complexity = Complexity;
			const double Y = Complexity == EPhysicsQueryComplexity::Complex ? 8 : 0;
			FPhysicsQueryHit Hit;
			ASSERT_TRUE(Scene.LineTraceSingle({-4, Y, 0}, {4, Y, 0}, Filter, Hit));
			EXPECT_EQ(Hit.ActorHandle, Handle);
			EXPECT_FALSE(Scene.LineTraceSingle({-4, 8 - Y, 0}, {4, 8 - Y, 0}, Filter, Hit));
			FTransform Start; Start.Translation = {-4, Y, 0};
			EXPECT_TRUE(Scene.SweepSingle(Query, Start, {8, 0, 0}, Filter, Hit));
			Start.Translation = {0, Y, 0};
			std::vector<FPhysicsQueryHit> Hits;
			ASSERT_TRUE(Scene.OverlapMulti(Query, Start, Filter, Hits));
			EXPECT_EQ(Hits.size(), 1u);
		}
	}
	for (const auto Policy : {EPhysicsCollisionTracePolicy::SimpleAsComplex, EPhysicsCollisionTracePolicy::ComplexAsSimple})
	{
		Body.TracePolicy = Policy;
		ASSERT_TRUE(Scene.UpdateBody(Handle, Body));
		for (const auto Complexity : {EPhysicsQueryComplexity::Simple, EPhysicsQueryComplexity::Complex})
		{
			FPhysicsQueryFilter Filter; Filter.Complexity = Complexity;
			const double Y = Policy == EPhysicsCollisionTracePolicy::ComplexAsSimple ? 8 : 0;
			FPhysicsQueryHit Hit;
			EXPECT_TRUE(Scene.LineTraceSingle({-4, Y, 0}, {4, Y, 0}, Filter, Hit));
			EXPECT_FALSE(Scene.LineTraceSingle({-4, 8 - Y, 0}, {4, 8 - Y, 0}, Filter, Hit));
		}
	}
	Body.ComplexTransform.Translation.y = 16;
	ASSERT_TRUE(Scene.UpdateBody(Handle, Body));
	FPhysicsQueryFilter Complex; Complex.Complexity = EPhysicsQueryComplexity::Complex;
	FPhysicsQueryHit Hit;
	EXPECT_TRUE(Scene.LineTraceSingle({-4, 16, 0}, {4, 16, 0}, Complex, Hit));
	EXPECT_FALSE(Scene.LineTraceSingle({-4, 8, 0}, {4, 8, 0}, Complex, Hit));
	ASSERT_TRUE(Scene.RemoveBody(Handle));
	EXPECT_EQ(Scene.CaptureQueryDiagnostics().Mutations.UniqueGeometryResources, 0u);
}

TEST(FPhysicsSimpleComplexTests, MixedAggregatePreservesGapsAndRejectsNestedOrMeshChildren)
{
	using namespace Durin;
	const auto Hull = MakeStage1CubeHull();
	std::array<FCollisionGeometryChild, 2> Children;
	Children[0].Geometry = Hull;
	Children[0].LocalTransform.Translation = {0, -3, 0};
	Children[1].Shape = FCollisionShape::MakeSphere(1);
	Children[1].LocalTransform.Translation = {0, 3, 0};
	Children[0].LocalTransform.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(90, FVectorConstants::Up) * 4.0;
	const auto Aggregate = FCollisionGeometryRef::MakeCompound(Children);
	ASSERT_TRUE(Aggregate);
	EXPECT_NEAR(Math::Length(Aggregate.GetChild(0)->LocalTransform.Rotation), 1.0, 1.e-12);
	for (const auto Algorithm : {CollisionGeometry::ECollisionQueryAlgorithm::Reference, CollisionGeometry::ECollisionQueryAlgorithm::Production})
	{
		FPhysicsQueryHit Hit;
		for (double Y : {-3.0, 3.0})
		{
			EXPECT_EQ(CollisionGeometry::Raycast({-4, Y, 0}, {4, Y, 0}, Aggregate, FTransform(), Algorithm, Hit), CollisionGeometry::ECollisionQueryStatus::Hit);
			FTransform Start; Start.Translation = {-4, Y, 0};
			EXPECT_EQ(CollisionGeometry::Sweep(FCollisionShape::MakeSphere(0.1), Start, {8, 0, 0}, Aggregate, FTransform(), Algorithm, Hit), CollisionGeometry::ECollisionQueryStatus::Hit);
			Start.Translation = {0, Y, 0};
			EXPECT_EQ(CollisionGeometry::Overlap(FCollisionShape::MakeSphere(0.1), Start, Aggregate, FTransform(), Algorithm, Hit), CollisionGeometry::ECollisionQueryStatus::Hit);
		}
		EXPECT_EQ(CollisionGeometry::Raycast({-4, 0, 0}, {4, 0, 0}, Aggregate, FTransform(), Algorithm, Hit), CollisionGeometry::ECollisionQueryStatus::Miss);
	}
	Children[0].Geometry = Aggregate;
	EXPECT_FALSE(FCollisionGeometryRef::MakeCompound(Children));
	Children[0].Geometry = FCollisionGeometryRef::MakeTriangleMesh(std::array<FVector3, 3>{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}}, std::array<uint32, 3>{0, 1, 2});
	EXPECT_FALSE(FCollisionGeometryRef::MakeCompound(Children));
}

TEST(FPhysicsBodySetupTests, AggregateArchivesReconstructRuntimeGeometryAndRejectInvalidEdits)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Source = NewObject<DBodySetup>();
	FSimpleCollisionElement Box; Box.Type = EBodySetupShapeType::Box; Box.Dimensions = {1, 2, 3}; Box.Transform.Translation = {2, 3, 4};
	FSimpleCollisionElement Convex; Convex.Type = EBodySetupShapeType::Convex;
	Convex.Vertices = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	ASSERT_TRUE(Source->SetSimpleCollision({Box, Convex}));
	FCollisionGeometryRef Original; ASSERT_TRUE(Source->BuildSimpleGeometry(Original));
	auto Invalid = Box; Invalid.Transform.Scale3D.x = 0;
	EXPECT_FALSE(Source->SetSimpleCollision({Invalid}));
	FCollisionGeometryRef After; ASSERT_TRUE(Source->BuildSimpleGeometry(After));
	EXPECT_EQ(After.GetIdentity(), Original.GetIdentity());
	EXPECT_FALSE(Source->SetSimpleCollision(std::vector<FSimpleCollisionElement>(65, Box)));
	auto* Property = Source->GetClass()->FindPropertyByName("SimpleCollision"); ASSERT_NE(Property, nullptr);
	for (const auto Purpose : {EArchivePurpose::Duplicate, EArchivePurpose::AuthoredPackage, EArchivePurpose::CookedPackage})
	{
		FByteBuffer Bytes; FObjectMemoryWriter Writer(Bytes, Purpose);
		SerializeReflectedPropertyValue(Writer, *Property, Source); ASSERT_FALSE(Writer.IsError());
		auto* Loaded = NewObject<DBodySetup>();
		FObjectMemoryReader Reader(Bytes, Purpose); SerializeReflectedPropertyValue(Reader, *Property, Loaded); ASSERT_FALSE(Reader.IsError());
		FCollisionGeometryRef Geometry; ASSERT_TRUE(Loaded->BuildSimpleGeometry(Geometry));
		EXPECT_EQ(Geometry.GetChildCount(), 2u);
		EXPECT_EQ(Geometry.GetChild(0)->LocalTransform.Translation, Box.Transform.Translation);
		EXPECT_EQ(Geometry.GetChild(1)->Geometry.GetKind(), ECollisionGeometryKind::ConvexHull);
		FVector3 Min, Max; ASSERT_TRUE(Geometry.GetLocalBounds(Min, Max));
		EXPECT_EQ(Min, FVector3(0)); EXPECT_EQ(Max, FVector3(3, 5, 7));
		MarkObjectHierarchyAsGarbage(Loaded);
	}
	MarkObjectHierarchyAsGarbage(Source); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsWorldTests, StaticMeshPrefersAuthoredSimpleAndExposesBothRepresentations)
{
	using namespace Durin;
	auto* World = CreatePhysicsWorld();
	if (!IsTaskSchedulerRunning()) ASSERT_TRUE(InitializeTaskScheduler(2));
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	auto* Actor = World->SpawnActor<ACameraActor>("DualMeshOwner");
	auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass(), "DualMesh"));
	auto* Mesh = DStaticMesh::CreateDebugTriangle(World);
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
	auto* Body = Mesh->GetBodySetup(); ASSERT_NE(Body, nullptr); Body->FinishPhysicsMeshes();
	ASSERT_TRUE(Body->GetResidentComplexGeometry());
	const auto OriginalComplex = Body->GetResidentComplexGeometry();
	ASSERT_TRUE(Body->SetSphere(0.25, {0, 4, 0})); Body->FinishPhysicsMeshes();
	Component->SetStaticMesh(Mesh); Component->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	ASSERT_EQ(World->GetPhysicsScene().GetBodyCount(), 1u);
	FHitResult Hit; FCollisionQueryParams Simple; Simple.Complexity = EPhysicsQueryComplexity::Simple;
	FCollisionQueryParams Complex; Complex.Complexity = EPhysicsQueryComplexity::Complex;
	EXPECT_TRUE(World->LineTraceSingleByChannel(Hit, {0, 4, 1}, {0, 4, -1}, ECollisionChannel::Visibility, Simple));
	EXPECT_FALSE(World->LineTraceSingleByChannel(Hit, {0, 4, 1}, {0, 4, -1}, ECollisionChannel::Visibility, Complex));
	// Primitive authoring has the same default selection as an authored aggregate.
	EXPECT_TRUE(World->LineTraceSingleByChannel(Hit, {0, 4, 1}, {0, 4, -1}, ECollisionChannel::Visibility));
	const auto Data = Mesh->GetPhysicsTriMeshData(); ASSERT_TRUE(Data);
	const FVector3 Center = (FVector3(Data->Positions[Data->Indices[0]]) + FVector3(Data->Positions[Data->Indices[1]]) + FVector3(Data->Positions[Data->Indices[2]])) / 3.0;
	EXPECT_TRUE(World->LineTraceSingleByChannel(Hit, Center + FVector3(0, 0, 1), Center - FVector3(0, 0, 1), ECollisionChannel::Visibility, Complex));
	Body->SetCollisionTraceMode(EBodySetupCollisionTraceMode::SimpleAsComplex); Body->FinishPhysicsMeshes();
	EXPECT_TRUE(World->LineTraceSingleByChannel(Hit, {0, 4, 1}, {0, 4, -1}, ECollisionChannel::Visibility, Complex));
	EXPECT_TRUE(World->LineTraceSingleByChannel(Hit, {0, 4, 1}, {0, 4, -1}, ECollisionChannel::Visibility));
	MarkObjectHierarchyAsGarbage(World); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsBodySetupTests, ExplicitQueriesRespectAvailabilityAndRejectInvalidSelections)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Body = NewObject<DBodySetup>(); ASSERT_TRUE(Body->SetBox(FVector3(1)));
	Body->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::ComplexOnly);
	FPhysicsBodyDesc Desc; EXPECT_FALSE(Body->PopulateCollisionGeometry(Desc, FTransform()));
	EXPECT_FALSE(Desc.SimpleGeometry); EXPECT_FALSE(Desc.ComplexGeometry);
	Body->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::SimpleAndComplex);
	ASSERT_TRUE(Body->BuildSimpleGeometry(Desc.SimpleGeometry));
	Body->PopulateCollisionGeometry(Desc, FTransform());
	FPhysicsScene Scene; const auto Handle = Scene.AddBody(Desc); ASSERT_TRUE(Handle.IsValid());
	FPhysicsQueryHit Hit;
	EXPECT_TRUE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, {}, Hit));
	FPhysicsQueryFilter Filter;
	Filter.Complexity = EPhysicsQueryComplexity::Simple;
	EXPECT_TRUE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, Filter, Hit));
	for (const auto Complexity : {EPhysicsQueryComplexity::Complex, static_cast<EPhysicsQueryComplexity>(255)})
	{
		Filter.Complexity = Complexity;
		EXPECT_FALSE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, Filter, Hit));
	}
	Body->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::SimpleOnly);
	Body->PopulateCollisionGeometry(Desc, FTransform()); EXPECT_TRUE(Desc.SimpleGeometry);
	Body->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::ComplexOnly);
	Body->PopulateCollisionGeometry(Desc, FTransform()); EXPECT_FALSE(Desc.SimpleGeometry); EXPECT_FALSE(Desc.ComplexGeometry);
	Body->SetCollisionTraceMode(EBodySetupCollisionTraceMode::SimpleAsComplex);
	EXPECT_FALSE(Body->PopulateCollisionGeometry(Desc, FTransform()));

	Desc.TracePolicy = static_cast<EPhysicsCollisionTracePolicy>(255);
	EXPECT_FALSE(Scene.UpdateBody(Handle, Desc)); EXPECT_TRUE(Scene.ContainsBody(Handle));
	MarkObjectHierarchyAsGarbage(Body); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsBodySetupTests, PrimitiveSettersUseOneAggregateAndClearWithoutHiddenFallback)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Body = NewObject<DBodySetup>();
	for (const auto Type : {EBodySetupShapeType::Box, EBodySetupShapeType::Sphere, EBodySetupShapeType::Capsule})
	{
		const auto Set = [&] {
			if (Type == EBodySetupShapeType::Box) return Body->SetBox({1, 2, 3}, {4, 5, 6});
			if (Type == EBodySetupShapeType::Sphere) return Body->SetSphere(1, {4, 5, 6});
			return Body->SetCapsule(1, 3, {4, 5, 6});
		};
		ASSERT_TRUE(Set());
		ASSERT_EQ(Body->GetSimpleCollision().size(), 1u);
		EXPECT_EQ(Body->GetSimpleCollision().front().Type, Type);
		EXPECT_EQ(Body->GetSimpleCollision().front().Transform.Translation, FVector3(4, 5, 6));
		FCollisionGeometryRef Geometry;
		ASSERT_TRUE(Body->BuildSimpleGeometry(Geometry));
		ASSERT_EQ(Geometry.GetChildCount(), 1u);
		EXPECT_EQ(Geometry.GetChild(0)->LocalTransform.Translation, FVector3(4, 5, 6));
		const auto Revision = Body->GetRevision();
		ASSERT_TRUE(Set()); EXPECT_EQ(Body->GetRevision(), Revision);
		EXPECT_FALSE(Body->SetBox({-1, 2, 3}));
		EXPECT_FALSE(Body->SetSphere(-1)); EXPECT_FALSE(Body->SetCapsule(1, -1));
		EXPECT_EQ(Body->GetRevision(), Revision);
		FCollisionGeometryRef Retained; ASSERT_TRUE(Body->BuildSimpleGeometry(Retained));
		EXPECT_EQ(Retained.GetIdentity(), Geometry.GetIdentity());
		FSimpleCollisionElement Replacement; Replacement.Type = EBodySetupShapeType::Sphere;
		Replacement.Dimensions = FVector3(0.5);
		ASSERT_TRUE(Body->SetSimpleCollision({Replacement, Replacement}));
		EXPECT_EQ(Body->GetSimpleCollision().size(), 2u);
		ASSERT_TRUE(Body->SetSimpleCollision({}));
		EXPECT_TRUE(Body->GetSimpleCollision().empty());
		EXPECT_FALSE(Body->BuildSimpleGeometry(Retained));
		EXPECT_FALSE(Body->BuildSimpleGeometry(Retained));
		EXPECT_FALSE(Body->IsValid());
	}
	MarkObjectHierarchyAsGarbage(Body); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsBodySetupTests, StaticMeshPublishesCompleteAggregateWithOneWorldTransform)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Mesh = NewObject<DStaticMesh>();
	auto* Body = NewObject<DBodySetup>(Mesh, "BodySetup");
	FSimpleCollisionElement Box;
	Box.Type = EBodySetupShapeType::Box;
	Box.Dimensions = {0.5, 0.5, 0.5};
	Box.Transform.Translation = {0, 3, 0};
	FSimpleCollisionElement Sphere;
	Sphere.Type = EBodySetupShapeType::Sphere;
	Sphere.Dimensions = {0.5, 0, 0};
	Sphere.Transform.Translation = {0, -3, 0};
	ASSERT_TRUE(Body->SetSimpleCollision({Box, Sphere}));
	ASSERT_TRUE(Mesh->SetBodySetup(Body));
	auto* Component = NewObject<DStaticMeshComponent>();
	Component->SetStaticMesh(Mesh);
	Component->SetWorldLocation({10, 0, 0});
	Component->SetCollisionProfileName(CollisionProfile::WorldStatic);
	FPhysicsBodyDesc Desc;
	ASSERT_TRUE(Component->BuildPhysicsBodyDesc(Desc));
	ASSERT_EQ(Desc.SimpleGeometry.GetChildCount(), 2u);
	EXPECT_EQ(Desc.SimpleTransform.Translation, FVector3(10, 0, 0));
	EXPECT_EQ(Desc.SimpleGeometry.GetChild(0)->LocalTransform.Translation, Box.Transform.Translation);
	EXPECT_EQ(Desc.SimpleGeometry.GetChild(1)->LocalTransform.Translation, Sphere.Transform.Translation);
	FPhysicsScene Scene;
	ASSERT_TRUE(Scene.AddBody(Desc).IsValid());
	FPhysicsQueryFilter Filter;
	Filter.Responses.fill(EPhysicsQueryResponse::Block);
	FPhysicsQueryHit Hit;
	for (double Y : {-3.0, 3.0})
	{
		EXPECT_TRUE(Scene.LineTraceSingle({8, Y, 0}, {12, Y, 0}, Filter, Hit));
		EXPECT_NEAR(Hit.Distance, 1.5, 1.0e-5);
	}
	EXPECT_FALSE(Scene.LineTraceSingle({8, 0, 0}, {12, 0, 0}, Filter, Hit));
	MarkObjectHierarchyAsGarbage(Component);
	MarkObjectHierarchyAsGarbage(Mesh);
}

TEST(FPhysicsBodySetupTests, UnifiedPrimitiveQueriesApplyElementAndWorldTransformsOnce)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Body = NewObject<DBodySetup>();
	for (const auto Type : {EBodySetupShapeType::Box, EBodySetupShapeType::Sphere, EBodySetupShapeType::Capsule})
	{
		if (Type == EBodySetupShapeType::Box) ASSERT_TRUE(Body->SetBox({0.5, 0.5, 0.5}, {0, 4, 0}));
		else if (Type == EBodySetupShapeType::Sphere) ASSERT_TRUE(Body->SetSphere(0.5, {0, 4, 0}));
		else ASSERT_TRUE(Body->SetCapsule(0.5, 1, {0, 4, 0}));
		FPhysicsBodyDesc LocalDesc;
		ASSERT_TRUE(Body->PopulateCollisionGeometry(LocalDesc, FTransform{}));
		const auto* Element = LocalDesc.SimpleGeometry.GetChild(0);
		ASSERT_NE(Element, nullptr);
		EXPECT_EQ(Element->LocalTransform.Translation, FVector3(0, 4, 0));
		for (const double Sign : {-1.0, 1.0})
		{
			FTransform World; World.Translation = {8, 2, 3}; World.Scale3D = {Sign * 2, 3, 1};
			World.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(45, FVectorConstants::Up);
			FPhysicsBodyDesc Desc;
			ASSERT_TRUE(Body->BuildSimpleGeometry(Desc.SimpleGeometry));
			Desc.SimpleTransform = World;
			Body->PopulateCollisionGeometry(Desc, World);
			FPhysicsScene Scene;
			if (Sign < 0)
			{
				EXPECT_FALSE(Scene.AddBody(Desc).IsValid());
				continue;
			}
			ASSERT_TRUE(Scene.AddBody(Desc).IsValid());
			const auto Center = FVector3(World.ToMatrix() * FVector4(0, 4, 0, 1));
			for (const auto Complexity : {EPhysicsQueryComplexity::Simple})
			{
				FPhysicsQueryFilter Filter; Filter.Complexity = Complexity; FPhysicsQueryHit Hit;
				EXPECT_TRUE(Scene.LineTraceSingle(Center + FVector3(0, 0, 4), Center - FVector3(0, 0, 4), Filter, Hit));
				EXPECT_FALSE(Scene.LineTraceSingle(World.Translation + FVector3(0, 0, 4), World.Translation - FVector3(0, 0, 4), Filter, Hit));
				FTransform Probe; Probe.Translation = Center;
				std::vector<FPhysicsQueryHit> Hits;
				EXPECT_TRUE(Scene.OverlapMulti(FCollisionShape::MakeSphere(0.1), Probe, Filter, Hits));
			}
		}
	}
	MarkObjectHierarchyAsGarbage(Body); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsBodySetupTests, CollisionPolicyEditsLeavePackageDirtyingToTheCaller)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	const std::array Mounts{FMountPoint{.VirtualRoot = "/CollisionPolicy/", .Owner = EMountOwner::Test,
		.Root = Testing::GetTestWorkDirectory() / "CollisionPolicy", .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture MountFixture(Mounts);
	ASSERT_TRUE(MountFixture.IsValid());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CollisionPolicy/Mesh", Path));
	DStaticMesh* Mesh = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Mesh));
	auto* Package = Mesh->GetPackage();
	Package->ClearDirty();
	ASSERT_EQ(Mesh->GetBodySetup(), nullptr);
	Mesh->SetCollisionSourceMode(EBodySetupCollisionSourceMode::ConvexHullFromLOD0);
	auto* Setup = Mesh->GetBodySetup();
	ASSERT_NE(Setup, nullptr);
	Mesh->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::ComplexOnly);
	Setup->SetCollisionTraceMode(EBodySetupCollisionTraceMode::SimpleAsComplex);
	EXPECT_FALSE(Package->IsDirty());
	Setup->Modify();
	Setup->SetCollisionTraceMode(EBodySetupCollisionTraceMode::SimpleAndComplex);
	EXPECT_TRUE(Package->IsDirty());
	MarkObjectHierarchyAsGarbage(Package);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPhysicsBodySetupTests, PrimitiveAggregatePackagesAndDuplicatesPreserveGeometry)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	const auto Root = Testing::GetTestWorkDirectory() / "UnifiedSimplePackages";
	Testing::RegisterMountPointForTests("/UnifiedSimplePackages/", Root.generic_string() + "/");
	for (uint32 Kind = 0; Kind < 4; ++Kind)
	{
		std::optional<Durin::UnifiedError::FError> LoadedError;
		FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate(std::format("/UnifiedSimplePackages/Body{}", Kind), Path));
		DBodySetup* Body = nullptr; ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Body));
		Body->GetPackage()->ClearDirty();
		if (Kind == 0) ASSERT_TRUE(Body->SetBox({1, 2, 3}, {4, 5, 6}));
		else if (Kind == 1) ASSERT_TRUE(Body->SetSphere(1, {4, 5, 6}));
		else if (Kind == 2) ASSERT_TRUE(Body->SetCapsule(1, 3, {4, 5, 6}));
		else
		{
			FSimpleCollisionElement Element; Element.Type = EBodySetupShapeType::Sphere; Element.Dimensions = FVector3(1);
			Element.Transform.Translation = {4, 5, 6}; ASSERT_TRUE(Body->SetSimpleCollision({Element, Element}));
		}
		EXPECT_FALSE(Body->GetPackage()->IsDirty());
		ASSERT_TRUE(SavePackage(Body->GetPackage())); ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
		const auto Loaded = LoadObject<DBodySetup>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedError);
		ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
		const auto Copied = DuplicateObject(Loaded, Durin::GetTransientPackage(), "UnifiedSimpleDuplicate"); ASSERT_TRUE(Copied);
		for (auto* Current : {Loaded, *Copied})
		{
			EXPECT_EQ(Current->GetSimpleCollision().size(), Kind == 3 ? 2u : 1u);
			FCollisionGeometryRef Geometry; ASSERT_TRUE(Current->BuildSimpleGeometry(Geometry));
			EXPECT_EQ(Geometry.GetChild(0)->LocalTransform.Translation, FVector3(4, 5, 6));
		}
		MarkObjectHierarchyAsGarbage(*Copied); CollectGarbage(Durin::EObjectFlags::Standalone); ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(Path));
	}
}

TEST(FPhysicsBodySetupTests, AuthoringEntriesShareSelectionAndDoNotRepublishIdenticalData)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	for (const auto Mode : {EBodySetupCollisionSourceMode::ConvexHullFromLOD0, EBodySetupCollisionSourceMode::TriangleMeshFromLOD0})
	{
		auto* Body = NewObject<DBodySetup>();
		Body->SetCollisionSourceMode(Mode);
		const auto Generated = Mode == EBodySetupCollisionSourceMode::ConvexHullFromLOD0 ? MakeStage1CubeHull()
			: FCollisionGeometryRef::MakeTriangleMesh(std::array<FVector3, 3>{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}}, std::array<uint32, 3>{0, 1, 2});
		ASSERT_TRUE(Generated);
		ASSERT_TRUE(Body->InstallPhysicsMeshes(Mode == EBodySetupCollisionSourceMode::ConvexHullFromLOD0 ? Generated : FCollisionGeometryRef{},
			Mode == EBodySetupCollisionSourceMode::TriangleMeshFromLOD0 ? Generated : FCollisionGeometryRef{}));
		ASSERT_TRUE(Body->SetSphere(0.5, {0, 4, 0}));
		FCollisionGeometryRef Simple; FPhysicsBodyDesc Published;
		ASSERT_TRUE(Body->BuildSimpleGeometry(Simple)); ASSERT_TRUE(Body->PopulateCollisionGeometry(Published, FTransform()));
		EXPECT_NE(Simple.GetIdentity(), Generated.GetIdentity()); EXPECT_EQ(Published.SimpleGeometry.GetIdentity(), Simple.GetIdentity());
		const auto Revision = Body->GetRevision();
		ASSERT_TRUE(Body->SetSimpleCollision(Body->GetSimpleCollision()));
		ASSERT_TRUE(Body->SetSphere(0.5, {0, 4, 0}));
		EXPECT_EQ(Body->GetRevision(), Revision);
		ASSERT_TRUE(Body->PopulateCollisionGeometry(Published, FTransform())); EXPECT_EQ(Published.SimpleGeometry.GetIdentity(), Simple.GetIdentity());
		Body->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::ComplexOnly);
		EXPECT_EQ(Body->PopulateCollisionGeometry(Published, FTransform()), Mode == EBodySetupCollisionSourceMode::TriangleMeshFromLOD0);
		if (Mode == EBodySetupCollisionSourceMode::TriangleMeshFromLOD0) EXPECT_EQ(Published.ComplexGeometry.GetIdentity(), Generated.GetIdentity());
		Body->SetCollisionQueryPolicy(EBodySetupCollisionQueryPolicy::SimpleAndComplex);
		ASSERT_TRUE(Body->SetSimpleCollision({}));
		ASSERT_TRUE(Body->PopulateCollisionGeometry(Published, FTransform()));
		EXPECT_EQ((Mode == EBodySetupCollisionSourceMode::TriangleMeshFromLOD0 ? Published.ComplexGeometry : Published.SimpleGeometry).GetIdentity(), Generated.GetIdentity());
		MarkObjectHierarchyAsGarbage(Body);
	}
	for (const FName Name : {FName("ShapeType_DEPRECATED"), FName("Dimensions_DEPRECATED"), FName("Center_DEPRECATED"), FName("bPreferAuthoredSimpleCollision")})
		EXPECT_EQ(DBodySetup::StaticClass()->FindPropertyByName(Name), nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsBodySetupTests, UnifiedPrimitiveArchivesReconstructGeometryAndTraceMode)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	auto* Source = NewObject<DBodySetup>();
	for (const bool bAggregateAuthoring : {false, true})
	{
		ASSERT_TRUE(Source->SetCapsule(0.5, 1.5, {1, 2, 3}));
		if (bAggregateAuthoring) ASSERT_TRUE(Source->SetSimpleCollision(Source->GetSimpleCollision()));
		Source->SetCollisionTraceMode(EBodySetupCollisionTraceMode::SimpleAsComplex);
		for (const auto Purpose : {EArchivePurpose::AuthoredPackage, EArchivePurpose::CookedPackage, EArchivePurpose::Duplicate})
		{
			FByteBuffer Bytes; FObjectMemoryWriter Writer(Bytes, Purpose);
			Source->Serialize(Writer); ASSERT_FALSE(Writer.IsError());
			auto* Loaded = NewObject<DBodySetup>();
			FObjectMemoryReader Reader(Bytes, Purpose); Loaded->Serialize(Reader); ASSERT_FALSE(Reader.IsError());
			ASSERT_EQ(Loaded->GetSimpleCollision().size(), 1u);
			EXPECT_EQ(Loaded->GetCollisionTraceMode(), EBodySetupCollisionTraceMode::SimpleAsComplex);
			FCollisionGeometryRef Geometry;
			ASSERT_TRUE(Loaded->BuildSimpleGeometry(Geometry));
			ASSERT_EQ(Geometry.GetChildCount(), 1u);
			EXPECT_EQ(Geometry.GetChild(0)->LocalTransform.Translation, FVector3(1, 2, 3));
			EXPECT_EQ(Geometry.GetChild(0)->Shape.GetType(), ECollisionShapeType::Capsule);
			MarkObjectHierarchyAsGarbage(Loaded);
		}
	}
	MarkObjectHierarchyAsGarbage(Source); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FPhysicsSimpleComplexTests, PublicationMasksMatchUEAcrossMissingGeometryAndAllQueries)
{
	using namespace Durin;
	EXPECT_EQ(FPhysicsQueryFilter{}.Complexity, EPhysicsQueryComplexity::Simple);
	EXPECT_EQ(FCollisionQueryParams{}.Complexity, EPhysicsQueryComplexity::Simple);
	const auto Simple = FCollisionGeometryRef::MakePrimitive(FCollisionShape::MakeSphere(0.5));
	const auto Complex = FCollisionGeometryRef::MakeTriangleMesh(std::array<FVector3, 3>{{{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}}}, std::array<uint32, 3>{0, 1, 2});
	ASSERT_TRUE(Complex);
	for (const auto Policy : {EPhysicsCollisionTracePolicy::SimpleAndComplex, EPhysicsCollisionTracePolicy::SimpleAsComplex, EPhysicsCollisionTracePolicy::ComplexAsSimple})
		for (uint32 Availability = 0; Availability < 4; ++Availability)
		{
			SCOPED_TRACE(static_cast<int>(Policy));
			SCOPED_TRACE(Availability);
			FPhysicsBodyDesc Desc; Desc.TracePolicy = Policy;
			if (Availability & 1) Desc.SimpleGeometry = Simple;
			if (Availability & 2) Desc.ComplexGeometry = Complex;
			Desc.ComplexTransform.Translation.y = 4;
			FPhysicsScene Scene;
			const auto Handle = Scene.AddBody(Desc);
			EXPECT_EQ(Handle.IsValid(), Availability != 0);
			if (!Handle.IsValid()) continue;
			const bool bHasSimple = (Availability & 1) != 0;
			const bool bHasComplex = (Availability & 2) != 0;
			const auto Snapshot = Scene.CaptureBodies(); ASSERT_EQ(Snapshot.size(), 1u);
			EXPECT_EQ(bool(Snapshot[0].Desc.SimpleGeometry), bHasSimple && !(Policy == EPhysicsCollisionTracePolicy::ComplexAsSimple && bHasComplex));
			EXPECT_EQ(bool(Snapshot[0].Desc.ComplexGeometry), bHasComplex && !(Policy == EPhysicsCollisionTracePolicy::SimpleAsComplex && bHasSimple));
			for (const auto Execution : {EPhysicsSceneQueryExecutionPolicy::Reference, EPhysicsSceneQueryExecutionPolicy::Production, EPhysicsSceneQueryExecutionPolicy::Compare})
			{
				ASSERT_TRUE(Scene.SetQueryExecutionPolicy(Execution));
				for (const auto Complexity : {EPhysicsQueryComplexity::Simple, EPhysicsQueryComplexity::Complex})
				{
					FPhysicsQueryFilter Filter; Filter.Complexity = Complexity;
					for (uint32 Representation = 0; Representation < 2; ++Representation)
					{
						const bool bExpected = Representation == 0
							? bHasSimple && !(Policy == EPhysicsCollisionTracePolicy::ComplexAsSimple && bHasComplex)
									&& (Complexity == EPhysicsQueryComplexity::Simple || Policy == EPhysicsCollisionTracePolicy::SimpleAsComplex)
							: bHasComplex && !(Policy == EPhysicsCollisionTracePolicy::SimpleAsComplex && bHasSimple)
									&& (Complexity == EPhysicsQueryComplexity::Complex || Policy == EPhysicsCollisionTracePolicy::ComplexAsSimple);
						const FVector3 Center(0, Representation == 0 ? 0 : 4, 0);
						FPhysicsQueryHit Hit;
						EXPECT_EQ(Scene.LineTraceSingle(Center + FVector3(0, 0, 3), Center - FVector3(0, 0, 3), Filter, Hit), bExpected);
						FTransform Probe; Probe.Translation = Center + FVector3(0, 0, 3);
						EXPECT_EQ(Scene.SweepSingle(FCollisionShape::MakeSphere(0.1), Probe, {0, 0, -6}, Filter, Hit), bExpected);
						Probe.Translation = Center;
						std::vector<FPhysicsQueryHit> Hits;
						EXPECT_EQ(Scene.OverlapMulti(FCollisionShape::MakeSphere(0.1), Probe, Filter, Hits), bExpected);
						EXPECT_EQ(Hits.size(), bExpected ? 1u : 0u);
					}
				}
			}
			const auto Before = Scene.CaptureBodies().front().Desc;
			auto Invalid = Desc; Invalid.TracePolicy = static_cast<EPhysicsCollisionTracePolicy>(255);
			EXPECT_FALSE(Scene.UpdateBody(Handle, Invalid));
			EXPECT_EQ(Scene.CaptureBodies().front().Desc.SimpleGeometry.GetIdentity(), Before.SimpleGeometry.GetIdentity());
			ASSERT_TRUE(Scene.RemoveBody(Handle));
			EXPECT_EQ(Scene.CaptureQueryDiagnostics().Mutations.UniqueGeometryResources, 0u);
		}
}

TEST(FPhysicsSimpleComplexTests, MaskOnlyUpdatesReuseSpatialBoundsAndRejectEmptyPublication)
{
	using namespace Durin;
	FPhysicsScene Scene;
	auto Desc = MakeBoxBody({0, 0, 0});
	const auto Handle = Scene.AddBody(Desc); ASSERT_TRUE(Handle.IsValid());
	const auto Bounds = Scene.CaptureQueryDiagnostics().Mutations.BoundBuilds;
	FPhysicsQueryFilter Complex; Complex.Complexity = EPhysicsQueryComplexity::Complex;
	FPhysicsQueryHit Hit;
	EXPECT_FALSE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, Complex, Hit));
	Desc.TracePolicy = EPhysicsCollisionTracePolicy::SimpleAsComplex;
	ASSERT_TRUE(Scene.UpdateBody(Handle, Desc));
	EXPECT_TRUE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, Complex, Hit));
	EXPECT_EQ(Scene.CaptureQueryDiagnostics().Mutations.BoundBuilds, Bounds);
	EXPECT_EQ(Scene.CaptureQueryDiagnostics().Mutations.FilterOnlyUpdates, 1u);
	Desc.TracePolicy = EPhysicsCollisionTracePolicy::ComplexAsSimple;
	ASSERT_TRUE(Scene.UpdateBody(Handle, Desc));
	EXPECT_TRUE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, {}, Hit));
	EXPECT_FALSE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, Complex, Hit));
	EXPECT_EQ(Scene.CaptureQueryDiagnostics().Mutations.BoundBuilds, Bounds);
	const auto BodyBytes = Scene.CaptureQueryDiagnostics().Mutations.RetainedBodyBytes;
	EXPECT_GE(BodyBytes, sizeof(FPhysicsBodyDesc));
	ASSERT_TRUE(Scene.ResetQueryDiagnostics());
	EXPECT_EQ(Scene.CaptureQueryDiagnostics().Mutations.RetainedBodyBytes, BodyBytes);
	Desc.SimpleGeometry = {};
	EXPECT_FALSE(Scene.UpdateBody(Handle, Desc));
	EXPECT_TRUE(Scene.LineTraceSingle({-2, 0, 0}, {2, 0, 0}, {}, Hit));
	ASSERT_TRUE(Scene.RemoveBody(Handle));
	EXPECT_EQ(Scene.CaptureQueryDiagnostics().Mutations.UniqueGeometryResources, 0u);
}
