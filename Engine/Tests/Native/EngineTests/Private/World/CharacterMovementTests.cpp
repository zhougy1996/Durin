#include "GameplayTestSupport.h"
#include "WorldTestSupport.h"

#include "Actors/Character.h"
#include "Components/ShapeComponent.h"
#include "Components/MovingPlatformComponent.h"
#include "DObject/Package.h"
#include "Physics/PhysicsScene.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartitionGrid.h"
#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeHashSet.h"
#include "WorldLevelTestAccess.h"

namespace
{
	using namespace Durin;
	using namespace GameplayTestSupport;

	class FTestCharacter final : public ACharacter
	{
	public:
		explicit FTestCharacter(const FObjectInitializer& Init) : ACharacter(Init, 0.4, 1.0)
		{
			auto& Settings = GetCharacterMovement()->Settings;
			Settings.MaxSpeed = 6;
			Settings.Acceleration = 24;
			Settings.Braking = 32;
			Settings.JumpSpeed = 8;
		}

		FVector3 Direction{0.0};
		int Requests = 0;
		int CustomCalls = 0;
		int BlockedRides = 0;
		auto OnUnableToFollowBaseMove(const FVector3&, const FHitResult& Hit) -> void override
		{
			EXPECT_TRUE(Hit.bBlockingHit);
			++BlockedRides;
		}
		std::string Events;
		std::function<void()> OnLanding;
		auto BuildMovementRequest(const FPawnControlIntent& Intent) -> FCharacterMovementRequest override
		{
			++Requests;
			return Direction == FVector3(0.0) ? ACharacter::BuildMovementRequest(Intent)
				: FCharacterMovementRequest{.Direction = Direction};
		}
		auto Landed(const FHitResult& Hit, const FVector3& Velocity) -> void override
		{
			EXPECT_EQ(GetCharacterMovement()->GetMovementMode(), ECharacterMovementMode::Falling);
			EXPECT_LT(Velocity.z, 0);
			EXPECT_GE(Hit.ImpactNormal.z, 0.7);
			Events += 'L';
			if (OnLanding) OnLanding();
		}
		auto OnMovementModeChanged(ECharacterMovementMode, uint8) -> void override
		{
			switch (GetCharacterMovement()->GetMovementMode())
			{
			case ECharacterMovementMode::Walking: Events += 'W'; break;
			case ECharacterMovementMode::Falling: Events += 'F'; break;
			case ECharacterMovementMode::Flying: Events += 'A'; break;
			case ECharacterMovementMode::Disabled: Events += 'D'; break;
			case ECharacterMovementMode::Custom: Events += 'C'; break;
			}
		}
		auto GetCustomMovement(uint8 Id, double Seconds) -> FCustomMovementStep override
		{
			++CustomCalls;
			if (Id == 1) return {{20, 0, 0}, std::min(0.02, Seconds), ECharacterMovementMode::Falling};
			if (Id == 2) return {{20, 0, 0}, 0};
			return {};
		}
	};

	class FCharacterGameMode final : public AGameMode
	{
	public:
		explicit FCharacterGameMode(const FObjectInitializer& Init) : AGameMode(Init) {}
		auto GetPlayerControllerClass() const -> DClass* override { return IntentControllerClass(); }
		auto GetDefaultPawnClass() const -> DClass* override
		{
			return GetTestClass<FTestCharacter, ACharacter>("Durin::Tests::FTestCharacter");
		}
	};

	class FCharacterTests : public testing::Test
	{
	protected:
		using Mode = ECharacterMovementMode;
		DWorld* World = nullptr;
		FTestCharacter* Character = nullptr;
		DCharacterMovementComponent* Movement = nullptr;
		FIntentPlayerController* Controller = nullptr;

		auto Start(double Z = 0.0) -> void
		{
			SpawnPlayerStart(*World, "Start", {0, 0, Z});
			ASSERT_TRUE(World->TryStartPlay(GetTestClass<FCharacterGameMode, AGameMode>("Durin::Tests::FCharacterGameMode")));
			Controller = static_cast<FIntentPlayerController*>(World->GetLocalPlayerController());
			Character = static_cast<FTestCharacter*>(Controller->GetPawn());
			Movement = Character->GetCharacterMovement();
		}
		auto Box(FVector3 Center, FVector3 Extent, double Angle = 0.0) -> DBoxComponent*
		{
			auto* Actor = World->SpawnActor<ACameraActor>();
			auto* Shape = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Box"));
			EXPECT_TRUE(Shape->SetBoxHalfExtent(Extent));
			EXPECT_TRUE(Shape->SetCollisionProfileName(CollisionProfile::WorldStatic));
			FTransform Transform;
			Transform.Translation = Center;
			Transform.Rotation = Math::MakeQuaternionFromAxisAngleDegrees(Angle, FVectorConstants::Right);
			Shape->SetWorldTransform(Transform);
			return Shape;
		}
		auto Floor() -> void { Box({0, 0, -0.5}, {50, 50, 0.5}); }
		auto Position() const -> FVector3 { return Character->GetActorTransform().Translation; }
		auto Advance(int Count = 1, float Delta = 1.f / 60.f) -> void
		{
			for (int Index = 0; Index < Count; ++Index) World->Tick({.DeltaSeconds = Delta});
		}
		auto SetUp() -> void override { World = CreateWorld(); }
		auto TearDown() -> void override
		{
			if (World->HasBegunPlay()) World->EndPlay();
			MarkObjectHierarchyAsGarbage(World);
			CollectGarbage(EObjectFlags::Standalone);
		}
	};
}

TEST_F(FCharacterTests, NeutralDispatchPauseTransferAndRestart)
{
	Start(4);
	ASSERT_EQ(Character->GetRootComponent(), Character->GetCapsuleComponent());
	ASSERT_TRUE(Movement->IsRegistered());
	EXPECT_EQ(Character->FindComponentsByClass<DPawnMovementComponent>().size(), 1u);
	const auto Result = DuplicateObject(Character, GetTransientPackage(), "CharacterCopy");
	ASSERT_TRUE(Result) << ToString(Result.error());
	auto* Copy = *Result;
	ASSERT_NE(Copy, nullptr);
	EXPECT_EQ(Copy->GetRootComponent(), Copy->GetCapsuleComponent());
	ASSERT_NE(Copy->GetCharacterMovement(), nullptr);
	EXPECT_EQ(Copy->GetCharacterMovement()->GetOwner(), Copy);
	MarkObjectHierarchyAsGarbage(Copy);
	ASSERT_TRUE(Controller->SubmitDirect({.Move = {0, 1}}));
	Controller->UnPossess();
	World->SetPaused(true);
	Advance();
	EXPECT_EQ(Character->Requests, 0);
	World->RequestSingleStep();
	Advance(2, 1.f);
	EXPECT_EQ(Character->Requests, 1);
	EXPECT_NEAR(Position().z, 3.975, 1.e-7);
	EXPECT_EQ(Position().x, 0);
	EXPECT_TRUE(World->DestroyActor(Character));
	EXPECT_TRUE(World->GetGameMode()->RestartPlayer(Controller));
	EXPECT_NE(Cast<ACharacter>(Controller->GetPawn()), nullptr);
}

TEST_F(FCharacterTests, JumpEdgeApexAndLanding)
{
	Floor();
	Start();
	ASSERT_TRUE(Controller->SubmitDirect({.bJumpPressed = true}));
	Advance();
	ASSERT_TRUE(Controller->SubmitDirect({.bJumpPressed = true}));
	Advance(23);
	EXPECT_NEAR(Position().z, 1.6, 1.e-5);
	Advance(30);
	EXPECT_EQ(Character->Events, "FLW");
	EXPECT_TRUE(Movement->IsGrounded());
	EXPECT_NEAR(Position().z, 0.001, 1.e-6);
}

TEST_F(FCharacterTests, LandingCanDisableMovement)
{
	Floor();
	Start(0.1);
	Character->OnLanding = [&] { Movement->SetMovementMode(Mode::Disabled); };
	Movement->SetVelocity({0, 0, -10});
	Advance(2, 0.05f);
	EXPECT_EQ(Character->Events, "FLD");
	EXPECT_EQ(Movement->GetVelocity(), FVector3(0));
}

TEST_F(FCharacterTests, LandingCanDestroyOwner)
{
	Floor();
	Start(0.1);
	bool bDestroyed = false;
	Character->OnLanding = [&] { bDestroyed = World->DestroyActor(Character); };
	Movement->SetVelocity({0, 0, -10});
	Advance(2, 0.05f);
	EXPECT_TRUE(bDestroyed);
	EXPECT_EQ(Controller->GetPawn(), nullptr);
}

TEST_F(FCharacterTests, CeilingImpactConsumesOnlyElapsedTime)
{
	Floor();
	Box({0, 0, 2.15}, {2, 2, 0.1});
	Start();
	ASSERT_TRUE(Controller->SubmitDirect({.bJumpPressed = true}));
	Advance(1, 0.05f);
	EXPECT_LT(Position().z, 0.05);
	EXPECT_LT(Movement->GetVelocity().z, 0);
	Advance(6);
	EXPECT_EQ(Character->Events, "FLW");
}

TEST_F(FCharacterTests, GlancingSlideStopsInsideCorner)
{
	Floor();
	Box({2, 0, 1}, {0.25, 5, 1});
	Box({0, 3, 1}, {5, 0.25, 1});
	Start();
	Character->Direction = {1, 1, 0};
	Advance(90);
	EXPECT_NEAR(Position().x, 1.35, 0.002);
	EXPECT_NEAR(Position().y, 2.35, 0.002);
	EXPECT_TRUE(Movement->IsGrounded());
}

TEST_F(FCharacterTests, RecoversInitialPenetrationAndRefreshesSupport)
{
	Floor();
	Start(-0.03);
	Advance(10);
	EXPECT_NEAR(Position().z, 0.001, 1.e-5);
	EXPECT_TRUE(Movement->IsGrounded());
	auto Pose = Character->GetActorTransform();
	Pose.Translation.z = 3;
	ASSERT_TRUE(Character->SetActorTransform(Pose));
	EXPECT_FALSE(Movement->IsGrounded());
	Advance();
	EXPECT_LT(Position().z, 3);
}

class FCharacterContactTests : public FCharacterTests, public testing::WithParamInterface<EPhysicsSceneQueryExecutionPolicy>
{
protected:
	auto SetUp() -> void override
	{
		FCharacterTests::SetUp();
		ASSERT_TRUE(World->GetPhysicsScene().SetQueryExecutionPolicy(GetParam()));
	}
};

INSTANTIATE_TEST_SUITE_P(Queries, FCharacterContactTests, testing::Values(
	EPhysicsSceneQueryExecutionPolicy::Reference, EPhysicsSceneQueryExecutionPolicy::Production,
	EPhysicsSceneQueryExecutionPolicy::Compare));

TEST_P(FCharacterContactTests, RejectsHighStepWithoutPublishingProbes)
{
	Floor();
	Box({2, 0, 0.23}, {0.5, 2, 0.23});
	auto* Trigger = Box({2, 0, 2.435}, {2, 1, 0.002});
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	Start();
	int Touches = 0;
	Character->OnActorBeginOverlap.AddLambda([&](auto&, auto) { ++Touches; });
	Character->Direction.x = 1;
	Advance(45);
	EXPECT_LT(Position().x, 1.11);
	EXPECT_EQ(Touches, 0);
}

TEST_P(FCharacterContactTests, BlockedHeadroomRejectsLowStep)
{
	Floor();
	Box({2, 0, 0.22}, {0.5, 2, 0.22});
	Box({1.5, 0, 2.35}, {1, 2, 0.1});
	Start();
	Character->Direction.x = 1;
	Advance(45);
	EXPECT_LT(Position().x, 1.11);
	EXPECT_NEAR(Position().z, 0.001, 1.e-5);
}

TEST_P(FCharacterContactTests, AscendsAndDescendsRamp)
{
	Box({0, 0, -0.25}, {10, 3, 0.25}, -12);
	Start(0.05);
	Character->Direction.x = 1;
	Advance(30);
	EXPECT_GT(Position().z, 0.4);
	EXPECT_TRUE(Movement->IsGrounded());
	Character->Direction.x = -1;
	Advance(60);
	EXPECT_LT(Position().z, 0.05);
	EXPECT_TRUE(Movement->IsGrounded());
}

TEST_P(FCharacterContactTests, SlopeThresholdDistinguishesSupport)
{
	const double Angle = std::acos(0.7) * 180.0 / 3.141592653589793;
	Box({0, 0, -0.25}, {10, 3, 0.25}, -Angle + 0.5);
	Box({0, 10, -0.25}, {10, 3, 0.25}, -Angle - 0.5);
	Start(0.3);
	EXPECT_TRUE(Movement->IsGrounded());
	auto Pose = Character->GetActorTransform();
	Pose.Translation.y = 10;
	ASSERT_TRUE(Character->SetActorTransform(Pose));
	EXPECT_FALSE(Movement->IsGrounded());
}

TEST_P(FCharacterContactTests, ThinTriggerPublishesOneOrderedPair)
{
	auto* Trigger = Box({0, 0, 3.3}, {2, 2, 0.01});
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	Start(4);
	std::string Events;
	auto* Capsule = Character->GetCapsuleComponent();
	Capsule->OnComponentBeginOverlap.AddLambda([&](auto&, auto) { Events += '+'; });
	Character->OnActorBeginOverlap.AddLambda([&](auto&, auto) { Events += 'A'; });
	Capsule->OnComponentEndOverlap.AddLambda([&](auto&, auto) { Events += '-'; });
	Character->OnActorEndOverlap.AddLambda([&](auto&, auto) { Events += 'a'; });
	Movement->SetVelocity({0, 0, -64});
	Advance(2, 0.05f);
	EXPECT_EQ(Events, "+A-a");
}

TEST_P(FCharacterContactTests, StepAndOverheadTouch)
{
	Floor();
	Box({2, 0, 0.22}, {0.5, 2, 0.22});
	auto* Trigger = Box({2, 0, 2.435}, {2, 1, 0.002});
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	Start();
	std::string Touches;
	Character->OnActorBeginOverlap.AddLambda([&](auto&, auto) { Touches += '+'; });
	Character->OnActorEndOverlap.AddLambda([&](auto&, auto) { Touches += '-'; });
	Character->Direction.x = 1;
	Advance(90);
	EXPECT_GT(Position().x, 3);
	EXPECT_EQ(Touches, "+-");
}

TEST_F(FCharacterTests, LandingCanSelectFlightAndUseRemainingTime)
{
	Floor();
	Start(0.1);
	Character->OnLanding = [&] {
		Movement->SetMovementMode(Mode::Flying);
		Movement->SetVelocity({0, 0, 4});
	};
	Movement->SetVelocity({0, 0, -10});
	Advance(1, 0.05f);
	EXPECT_EQ(Character->Events, "FLA");
	EXPECT_GT(Position().z, 0.1);
	EXPECT_LT(Position().z, 0.17);
}

TEST_F(FCharacterTests, FlightBrakesInThreeDimensionsAndReturnsToGround)
{
	Floor();
	Box({2, 0, 1}, {0.25, 5, 5});
	Start(0.02);
	Movement->SetMovementMode(Mode::Flying);
	Advance();
	EXPECT_NEAR(Position().z, 0.02, 1.e-8);
	Character->Direction = {1, 0.5, 1};
	Advance(30);
	EXPECT_NEAR(Position().x, 1.35, 0.002);
	EXPECT_GT(Position().y, 0.5);
	EXPECT_GT(Position().z, 1);
	Character->Direction = {};
	Advance(20);
	EXPECT_NEAR(Math::Length(Movement->GetVelocity()), 0, 1.e-6);
	Movement->SetMovementMode(Mode::Walking);
	Advance();
	EXPECT_EQ(Movement->GetMovementMode(), Mode::Falling);
	Advance(60);
	EXPECT_TRUE(Movement->IsGrounded());
}

TEST_F(FCharacterTests, CustomDashAndInvalidHandlersReturnToFalling)
{
	Start(4);
	Movement->SetMovementMode(Mode::Custom, 1);
	Advance(1, 0.05f);
	EXPECT_EQ(Character->CustomCalls, 1);
	EXPECT_EQ(Movement->GetMovementMode(), Mode::Falling);
	EXPECT_NEAR(Position().z, 3.991, 1.e-6);
	EXPECT_GT(Position().x, 0.4);
	for (uint8 Id : {2, 3})
	{
		Movement->SetMovementMode(Mode::Custom, Id);
		Advance();
		EXPECT_EQ(Movement->GetMovementMode(), Mode::Falling);
		EXPECT_EQ(Movement->GetCustomMovementMode(), 0);
	}
	EXPECT_EQ(Character->CustomCalls, 3);
}

TEST_F(FCharacterTests, BlockedDashCannotTunnel)
{
	Box({0.65, 0, 1}, {0.1, 2, 3});
	Start();
	Movement->SetMovementMode(Mode::Custom, 1);
	Advance(1, 0.05f);
	EXPECT_NEAR(Position().x, 0.15, 1.e-5);
	EXPECT_LT(Position().z, 0);
	EXPECT_EQ(Character->CustomCalls, 1);
}

TEST_F(FCharacterTests, DefaultCharacterHasIndependentDimensionsAndSpeed)
{
	Floor();
	Start();
	auto* Other = World->SpawnActor<ACharacter>("Other");
	auto Pose = Other->GetActorTransform();
	Pose.Translation.y = 5;
	ASSERT_TRUE(Other->SetActorTransform(Pose));
	Controller->Possess(Other);
	EXPECT_NE(Other->GetCapsuleComponent()->GetCapsuleRadius(), Character->GetCapsuleComponent()->GetCapsuleRadius());
	Other->GetCharacterMovement()->Settings.MaxSpeed = 3;
	for (int Frame = 0; Frame < 60; ++Frame)
	{
		ASSERT_TRUE(Controller->SubmitDirect({.Move = {0, 1}}));
		Advance();
	}
	EXPECT_NEAR(Other->GetActorTransform().Translation.x, 2.775, 1.e-5);
	EXPECT_NEAR(Other->GetActorTransform().Translation.z, 0.001, 1.e-5);
}

TEST_F(FCharacterTests, InvalidDeltaDropsLookAndDestroyedCapsuleStopsDispatch)
{
	Start();
	ASSERT_TRUE(Controller->SubmitDirect({.Look = {1, 0}}));
	Character->Tick(std::numeric_limits<float>::quiet_NaN());
	EXPECT_FALSE(Character->HasPendingControlIntent());
	EXPECT_EQ(Character->Requests, 0);
	Character->GetCapsuleComponent()->DestroyComponent();
	Advance();
	EXPECT_EQ(Character->Requests, 0);
}

TEST_F(FCharacterTests, AirControlAndRelocatedStaticFloorAreReevaluated)
{
	auto* Shelf = Box({0, 0, -0.5}, {3, 3, 0.5});
	Shelf->SetPhysicsBodyMotionType(EPhysicsBodyMotionType::Static);
	Start();
	Advance();
	ASSERT_TRUE(Movement->IsGrounded());
	Movement->Settings.AirControl = 0;
	Character->Direction.x = 1;
	Shelf->SetWorldLocation({0, 0, -2.5});
	EXPECT_FALSE(Movement->IsGrounded());
	Advance(5);
	EXPECT_LT(Position().z, 0);
	EXPECT_DOUBLE_EQ(Position().x, 0);
	Advance(40);
	EXPECT_TRUE(Movement->IsGrounded());
	EXPECT_GT(Position().x, 0);
}

TEST_P(FCharacterContactTests, UnsupportedLipDoesNotPublishStep)
{
	Floor();
	Box({1.501, 0, 0.2}, {0.001, 2, 0.2});
	auto* Trigger = Box({2, 0, 2.435}, {2, 1, 0.002});
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	Start();
	int Touches = 0;
	Character->OnActorBeginOverlap.AddLambda([&](auto&, auto) { ++Touches; });
	Character->Direction.x = 1;
	Advance(45);
	EXPECT_LT(Position().x, 1.11);
	EXPECT_EQ(Touches, 0);
}

TEST_F(FCharacterTests, OverlapCanDestroyCharacterDuringDispatch)
{
	Box({0, 0, 3.3}, {2, 2, 0.01})->SetCollisionProfileName(CollisionProfile::Trigger);
	Start(4);
	bool bDestroyed = false;
	Character->OnActorBeginOverlap.AddLambda([&](auto&, auto) { bDestroyed = World->DestroyActor(Character); });
	Movement->SetVelocity({0, 0, -64});
	Advance(2, 0.05f);
	EXPECT_TRUE(bDestroyed);
	EXPECT_EQ(Controller->GetPawn(), nullptr);
}

TEST_P(FCharacterContactTests, LateRegisteredPlatformTicksBeforeRiderOnceIncludingSingleStep)
{
	Start();
	auto* Deck = Box({0, 0, -0.5}, {6, 6, 0.5});
	Advance();
	ASSERT_EQ(Character->GetMovementBase(), Deck);
	auto* Driver = Cast<DMovingPlatformComponent>(Deck->GetOwner()->AddInstanceComponent(
		DMovingPlatformComponent::StaticClass(), "Driver"));
	ASSERT_NE(Driver, nullptr);
	Driver->LinearVelocity = {3, -2, 1};
	Controller->UnPossess();
	World->SetPaused(true);
	Advance(2);
	EXPECT_DOUBLE_EQ(Position().x, 0);
	World->RequestSingleStep();
	Advance(2, 0.05f);
	ExpectVectorNear(Position(), {0.15, -0.1, 0.051}, 1.e-6);
	EXPECT_EQ(Character->Requests, 2);
	World->SetPaused(false);
	Driver->LinearVelocity.z = -3;
	Advance(10, 0.05f);
	ExpectVectorNear(Position(), {1.65, -1.1, -1.449}, 1.e-6);
	EXPECT_TRUE(Movement->IsGrounded());
	EXPECT_EQ(Movement->GetVelocity(), FVector3(0));
	EXPECT_EQ(Character->GetAttachParentActor(), nullptr);
}

TEST_F(FCharacterTests, RotationUsesFeetAndPreservesWalkingRelativeToDeck)
{
	auto* Deck = Box({-2, 0, -0.5}, {8, 8, 0.5});
	Start();
	Advance();
	ASSERT_EQ(Character->GetMovementBase(), Deck);
	Deck->SetWorldRotation(Math::MakeQuaternionFromAxisAngleDegrees(90, FVectorConstants::Up));
	Advance();
	ExpectVectorNear(Position(), {-2, 2, 0.001}, 1.e-6);
	EXPECT_NEAR(Math::QuaternionToEulerDegrees(Character->GetActorTransform().Rotation).z, 90, 1.e-6);
	Character->Direction.y = 1;
	Advance(15);
	EXPECT_NEAR(Position().y, 2.75, 1.e-6);
	Character->Direction = {};
	Movement->SetVelocity(FVector3(0));
	Movement->Settings.bIgnoreBaseRotation = true;
	Deck->SetWorldRotation(Math::MakeQuaternionFromAxisAngleDegrees(180, FVectorConstants::Up));
	Advance();
	ExpectVectorNear(Position(), {-4.75, 0, 0.001}, 1.e-6);
	EXPECT_NEAR(Math::QuaternionToEulerDegrees(Character->GetActorTransform().Rotation).z, 90, 1.e-6);
}

TEST_F(FCharacterTests, JumpInheritsLinearAndAngularVelocityOnce)
{
	auto* Deck = Box({-2, 0, -0.5}, {8, 8, 0.5});
	Start();
	Advance();
	Movement->Settings.AirControl = 0;
	const double Seconds = 0.05f;
	auto Pose = Deck->GetWorldTransform();
	Pose.Translation += FVector3(3, 4, 1) * Seconds;
	Pose.Rotation = Math::MakeQuaternionFromAxisAngleRadians(Seconds, FVectorConstants::Up);
	Deck->SetWorldTransform(Pose);
	ASSERT_TRUE(Controller->SubmitDirect({.bJumpPressed = true}));
	Advance(1, Seconds);
	ASSERT_EQ(Movement->GetMovementMode(), Mode::Falling);
	EXPECT_EQ(Character->GetMovementBase(), nullptr);
	const FVector3 Expected(3 - 2 * std::sin(Seconds), 4 + 2 * std::cos(Seconds), 9 - 20 * Seconds);
	ExpectVectorNear(Movement->GetVelocity(), Expected, 1.e-6);
	Deck->SetWorldLocation({-20, 0, 0});
	Advance(1, Seconds);
	ExpectVectorNear(Movement->GetVelocity(), Expected + FVector3(0, 0, -20 * Seconds), 1.e-6);
	EXPECT_EQ(Movement->GetImpartedMovementBaseVelocity(), FVector3(0));
}

TEST_F(FCharacterTests, DepartureFlagsFilterVelocityWithoutChangingTransport)
{
	auto* Deck = Box({-2, 0, -0.5}, {8, 8, 0.5});
	Start();
	Advance();
	Movement->Settings.bImpartBaseAngularVelocity = false;
	Movement->Settings.bImpartBaseVelocityX = false;
	Movement->Settings.bImpartBaseVelocityZ = false;
	Deck->AddWorldOffset({0.1, 0.2, 0.3});
	Deck->SetWorldRotation(Math::MakeQuaternionFromAxisAngleDegrees(30, FVectorConstants::Up));
	Advance(1, 0.05f);
	EXPECT_NEAR(Position().z, 0.301, 1.e-6);
	ExpectVectorNear(Movement->GetImpartedMovementBaseVelocity(), {0, 4, 0}, 1.e-6);
	Movement->SetMovementMode(Mode::Flying);
	EXPECT_EQ(Character->GetMovementBase(), nullptr);
	EXPECT_EQ(Movement->GetVelocity(), FVector3(0));
}

TEST_P(FCharacterContactTests, SweptRideStopsAtWallAndPublishesThinTriggerOnce)
{
	auto* Deck = Box({0, 0, -0.5}, {12, 3, 0.5});
	auto* Trigger = Box({1, 0, 1}, {0.01, 2, 1});
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	Box({3, 0, 1}, {0.1, 2, 1});
	Start();
	Advance();
	std::string Events;
	Character->OnActorBeginOverlap.AddLambda([&](auto&, auto) { Events += '+'; });
	Character->OnActorEndOverlap.AddLambda([&](auto&, auto) { Events += '-'; });
	Deck->AddWorldOffset({5, 0, 0});
	Advance(2);
	EXPECT_NEAR(Position().x, 2.5, 1.e-6);
	EXPECT_EQ(Character->BlockedRides, 1);
	EXPECT_EQ(Events, "+-");
	EXPECT_EQ(Character->GetMovementBase(), Deck);
}

TEST_F(FCharacterTests, SwitchDetachAndDestroyNeverReplayOldBaseMotion)
{
	auto* First = Box({0, 0, -0.5}, {2, 2, 0.5});
	auto* Second = Box({6, 0, -0.5}, {2, 2, 0.5});
	Start();
	Advance();
	ASSERT_EQ(Character->GetMovementBase(), First);
	First->AddWorldOffset({0, 1, 0});
	Character->SetActorLocation({6, 0, 0.001});
	Advance();
	ASSERT_EQ(Character->GetMovementBase(), Second);
	ExpectVectorNear(Position(), {6, 0, 0.001}, 1.e-6);
	Second->AddWorldOffset({0, 0.2, 0});
	Advance();
	EXPECT_NEAR(Position().y, 0.2, 1.e-6);
	ASSERT_TRUE(World->DestroyActor(Second->GetOwner()));
	EXPECT_EQ(Character->GetMovementBase(), nullptr);
	Advance();
	EXPECT_EQ(Movement->GetMovementMode(), Mode::Falling);
	EXPECT_EQ(Movement->GetVelocity().y, 0);
	EXPECT_LT(Position().z, 0);
}

TEST_F(FCharacterTests, WalkOffAddsDeckVelocityThenLandingAcquiresNewBase)
{
	auto* Deck = Box({0, 0, -0.5}, {1, 4, 0.5});
	auto* Ground = Box({0, 0, -2.5}, {20, 20, 0.5});
	Start();
	Advance();
	Character->Direction.x = 1;
	Movement->Settings.AirControl = 0;
	for (int Frame = 0; Frame < 60 && Movement->GetMovementMode() == Mode::Walking; ++Frame)
	{
		Deck->AddWorldOffset({0, 0.05, 0});
		Advance();
	}
	ASSERT_EQ(Movement->GetMovementMode(), Mode::Falling);
	EXPECT_NEAR(Movement->GetVelocity().y, 3, 1.e-5);
	EXPECT_EQ(Character->GetMovementBase(), nullptr);
	Advance(48);
	EXPECT_EQ(Character->GetMovementBase(), Ground);
	EXPECT_EQ(Character->Events, "FLW");
}

TEST_F(FCharacterTests, CrossLevelDriverRunsOnceBeforePersistentRider)
{
	auto* Child = NewObject<DLevel>(World, "PlatformLevel");
	FWorldLevelTestAccess::Attach(*World, Child);
	auto* Actor = Child->SpawnActor<ACameraActor>("Ferry");
	auto* Deck = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Deck"));
	ASSERT_TRUE(Deck->SetBoxHalfExtent({5, 5, 0.5}));
	ASSERT_TRUE(Deck->SetCollisionProfileName(CollisionProfile::WorldStatic));
	Deck->SetWorldLocation({0, 0, -0.5});
	auto* Driver = Cast<DMovingPlatformComponent>(
		Actor->AddInstanceComponent(DMovingPlatformComponent::StaticClass(), "Sail"));
	Driver->LinearVelocity = {2, 0, 0};
	Start();
	ASSERT_EQ(Character->GetMovementBase(), Deck);
	Advance(3, 0.05f);
	EXPECT_NEAR(Position().x, 0.3, 1.e-6);
	EXPECT_NEAR(Deck->GetWorldLocation().x, 0.3, 1.e-6);
	EXPECT_EQ(Character->Requests, 3);
	World->EndPlay();
	EXPECT_EQ(Character->GetMovementBase(), nullptr);
	FWorldLevelTestAccess::Detach(*World, Child);
}

TEST_F(FCharacterTests, PhysicsPhaseTransportDoesNotRedispatchControl)
{
	auto* Deck = Box({0, 0, -0.5}, {5, 5, 0.5});
	auto* Driver = Cast<DMovingPlatformComponent>(
		Deck->GetOwner()->AddInstanceComponent(DMovingPlatformComponent::StaticClass(), "Lift"));
	ASSERT_TRUE(Driver->SetComponentTickGroup(ETickingGroup::Physics));
	Driver->LinearVelocity = {0, 0, 3};
	Start();
	Advance(3, 0.05f);
	EXPECT_EQ(Character->Requests, 3);
	EXPECT_NEAR(Position().z, 0.451, 1.e-6);
	EXPECT_TRUE(Movement->IsGrounded());
	EXPECT_FALSE(Movement->IsComponentTickEnabled());
	ASSERT_TRUE(Controller->SubmitDirect({.bJumpPressed = true}));
	Advance(1, 0.05f);
	EXPECT_EQ(Character->Requests, 4);
	EXPECT_NEAR(Movement->GetVelocity().z, 10, 1.e-6);
	EXPECT_NEAR(Position().z, 0.976, 1.e-6);
	EXPECT_EQ(Character->GetMovementBase(), nullptr);
}

TEST_F(FCharacterTests, LosingBlockingResponseDetachesBeforeTransport)
{
	auto* Deck = Box({0, 0, -0.5}, {5, 5, 0.5});
	Start();
	Advance();
	ASSERT_EQ(Character->GetMovementBase(), Deck);
	Deck->SetCollisionResponseToChannel(ECollisionChannel::Pawn, ECollisionResponse::Overlap);
	Deck->AddWorldOffset({2, 0, 0});
	EXPECT_EQ(Character->GetMovementBase(), nullptr);
	Advance();
	EXPECT_DOUBLE_EQ(Position().x, 0);
	EXPECT_EQ(Movement->GetMovementMode(), Mode::Falling);
}

TEST_F(FCharacterTests, ElevatorCannotPushRiderThroughCeiling)
{
	auto* Deck = Box({0, 0, -0.5}, {5, 5, 0.5});
	Box({0, 0, 2.35}, {5, 5, 0.1});
	Start();
	Advance();
	Deck->AddWorldOffset({0, 0, 0.35});
	Advance(3);
	EXPECT_EQ(Character->BlockedRides, 1);
	EXPECT_LE(Position().z, 0.25001);
	EXPECT_GE(Position().z, 0.24);
}

TEST_F(FCharacterTests, PlatformDriverRotatesAroundOwnerPivotAndStopsWithoutResidualSpeed)
{
	auto* Deck = Box({0, 0, -0.5}, {5, 5, 0.5});
	auto* Pivot = Deck->GetOwner();
	ASSERT_TRUE(Pivot->SetActorLocation({-2, 0, 0}));
	auto* Driver = Cast<DMovingPlatformComponent>(
		Pivot->AddInstanceComponent(DMovingPlatformComponent::StaticClass(), "Turntable"));
	Driver->AngularVelocityDegrees.z = 90;
	Start();
	Advance(60);
	ExpectVectorNear(Position(), {-2, 2, 0.001}, 1.e-5);
	ExpectVectorNear(Movement->GetImpartedMovementBaseVelocity(), {-Math::Pi<double>(), 0, 0}, 1.e-5);
	Driver->SetComponentTickEnabled(false);
	Advance();
	ExpectVectorNear(Movement->GetImpartedMovementBaseVelocity(), FVector3(0));
	ASSERT_TRUE(Controller->SubmitDirect({.bJumpPressed = true}));
	Advance();
	EXPECT_NEAR(Movement->GetVelocity().x, 0, 1.e-6);
}

TEST_F(FCharacterTests, ShuttleCarriesRiderAcrossReversalsAndFullPeriods)
{
	auto* Deck = Box({0, 0, -0.5}, {5, 5, 0.5});
	auto* Driver = Cast<DMovingPlatformComponent>(
		Deck->GetOwner()->AddInstanceComponent(DMovingPlatformComponent::StaticClass(), "Shuttle"));
	ASSERT_NE(Driver, nullptr);
	Driver->LinearVelocity = {2, 0, 1};
	Driver->OneWaySeconds = 0.75;
	Start();
	Advance(1, 1.f);
	ExpectVectorNear(Position(), {1, 0, 0.501}, 1.e-5);
	Advance(1, 3.5f);
	ExpectVectorNear(Position(), {0, 0, 0.001}, 1.e-5);
	EXPECT_EQ(Character->GetMovementBase(), Deck);
}
