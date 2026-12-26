#include "InteractionComponent.h"
#include "HealthComponent.h"
#include "Actors/Controller.h"
#include "Actors/Pawn.h"
#include "Components/ShapeComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/World.h"
#include "NativeDObjectTestSupport.h"
#include "NativeObjectEnvironment.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	[[maybe_unused]] auto* Environment = testing::AddGlobalTestEnvironment(new Testing::FObjectEnvironment);

	auto Dictionary() -> FGameplayTagDictionary
	{
		FGameplayTagsManager Manager;
		constexpr std::string_view Names[]{"Item.Key.Brass", "Damage.Environment", "Damage.Impact", "State.Dead"};
		EXPECT_TRUE(Manager.RegisterNativeTags("Fixture", Names));
		return Manager.Finalize();
	}

	template<class T>
	auto Add(AActor& Actor, FName Name) -> T*
	{
		return Cast<T>(Actor.AddInstanceComponent(T::StaticClass(), Name));
	}

	class FGameplayActionsTests : public testing::Test
	{
	protected:
		FGameplayTagDictionary Tags = Dictionary();
		DWorld* World = nullptr;
		APawn* Target = nullptr;
		DBoxComponent* Box = nullptr;
		DHealthComponent* Health = nullptr;
		AController* Controller = nullptr;
		APawn* User = nullptr;

		auto SetUp() -> void override
		{
			World = NewObject<DWorld>();
			ASSERT_TRUE(World->InitWorld());
			Target = World->SpawnActor<APawn>("Target");
			Box = Add<DBoxComponent>(*Target, "Box");
			ASSERT_TRUE(Box);
			ASSERT_TRUE(Box->SetBoxHalfExtent({0.5, 0.5, 0.5}));
			ASSERT_TRUE(Box->SetCollisionProfileName(CollisionProfile::WorldStatic));
			Box->SetWorldLocation({2.5, 0, 0});
			Health = Add<DHealthComponent>(*Target, "Health");
			ASSERT_TRUE(Health);
			ASSERT_TRUE(Health->Initialize(100, Tags));
			Controller = World->SpawnActor<AController>("Controller");
			User = World->SpawnActor<APawn>("User");
			ASSERT_TRUE(World->TryStartPlay());
			Controller->Possess(User);
		}

		auto TearDown() -> void override
		{
			if (World->HasBegunPlay()) World->EndPlay();
			MarkObjectHierarchyAsGarbage(World);
			CollectGarbage(EObjectFlags::Standalone);
		}

		auto Damage(double Amount) -> FDamageRequest
		{
			return {.Amount = Amount, .Category = Tags.Find("Damage.Environment")};
		}
	};

	TEST_F(FGameplayActionsTests, PointAndGenericShareOneDelivery)
	{
		FHitResult Hit;
		ASSERT_TRUE(World->LineTraceSingleByChannel(Hit, {0,0,0}, {3,0,0}, ECollisionChannel::Visibility));
		ASSERT_EQ(Hit.Component, Box);
		FDamageRequest Request{30, Tags.Find("Damage.Impact"), Controller, User, FPointDamage(Hit, {1,0,0})};
		std::string Order;
		Health->OnChanged = [&](const FHealthChange& Event) {
			Order += "C";
			EXPECT_EQ(Health->GetHealth(), Event.After);
			EXPECT_EQ(Health->IsDead(), Event.After == 0);
			EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Damage(10)), 0);
			EXPECT_EQ(DHealthComponent::Heal(*Target, 10), 0);
			if (Event.Damage && Event.Damage->Point)
			{
				EXPECT_EQ(Event.Damage->Instigator.Get(), Controller);
				EXPECT_EQ(Event.Damage->Causer.Get(), User);
				EXPECT_EQ(Event.Damage->Point->ImpactPoint, Hit.ImpactPoint);
				EXPECT_EQ(Event.Delta(), -30);
			}
		};
		Health->OnDeath = [&](const FHealthChange& Event) {
			Order += "D";
			EXPECT_EQ(Event.Requested, 150);
			EXPECT_EQ(Event.Delta(), -100);
		};
		EXPECT_EQ(DHealthComponent::Heal(*Target, 1), 0);
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 30);
		EXPECT_EQ(DHealthComponent::Heal(*Target, 60), 30);
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Damage(150)), 100);
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 0);
		EXPECT_EQ(DHealthComponent::Heal(*Target, 1), 0);
		EXPECT_EQ(Order, "CCCD");
	}

	TEST_F(FGameplayActionsTests, RejectsInvalidDamageBeforeDelivery)
	{
		Health->OnChanged = [](const auto&) { ADD_FAILURE(); };
		for (double Amount : {0., -1., std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
		{
			EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Damage(Amount)), 0);
			EXPECT_EQ(DHealthComponent::Heal(*Target, Amount), 0);
		}
		for (auto Tag : {"Damage", "Item.Key", "Missing"})
			EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, {10, Tags.Find(Tag)}), 0);
		auto Request = Damage(10);
		FHitResult Hit;
		Hit.Actor = Target;
		Hit.Component = Box;
		Request.Point.emplace(Hit, FVector3(1,0,0));
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 0);
		Request.Point->bBlockingHit = true;
		Request.Point->Direction = FVector3(0.);
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 0);
		Request.Point->Direction = FVector3(std::numeric_limits<double>::infinity());
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 0);
		Request.Point->Direction = FVector3(1,0,0);
		Request.Point->Primitive = Add<DBoxComponent>(*User, "Foreign");
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 0);
		Request.Point.reset();
		auto* Other = NewObject<DWorld>();
		ASSERT_TRUE(Other->InitWorld());
		ASSERT_TRUE(Other->TryStartPlay());
		Request.Causer = Other->SpawnActor<APawn>("Foreign");
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 0);
		Other->EndPlay();
		MarkObjectHierarchyAsGarbage(Other);
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Request), 0);
		EXPECT_EQ(DHealthComponent::ApplyDamage(*User, Damage(1)), 0);
		ASSERT_TRUE(Add<DHealthComponent>(*Target, "Duplicate"));
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Damage(1)), 0);
		EXPECT_EQ(Health->GetHealth(), 100);
	}

	TEST_F(FGameplayActionsTests, RetirementDuringChangeStopsDeath)
	{
		TStrongObjectPtr<DWorld> KeepWorld(World);
		TWeakObjectPtr<DHealthComponent> Weak = Health;
		Health->OnChanged = [&](const auto&) {
			EXPECT_TRUE(World->DestroyActor(Target));
			CollectGarbage(EObjectFlags::Standalone);
			EXPECT_FALSE(Weak.IsValid());
		};
		Health->OnDeath = [](const auto&) { ADD_FAILURE(); };
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Damage(100)), 100);
	}

	TEST_F(FGameplayActionsTests, ShutdownDuringChangeStopsDeath)
	{
		Health->OnChanged = [&](const auto&) { World->EndPlay(); };
		Health->OnDeath = [](const auto&) { ADD_FAILURE(); };
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Target, Damage(100)), 100);
	}

	class FInteractionTests : public FGameplayActionsTests
	{
	protected:
		DInteractionUserComponent* Actions = nullptr;
		DInteractionComponent* Endpoint = nullptr;
		auto SetUp() -> void override
		{
			ASSERT_NO_FATAL_FAILURE(FGameplayActionsTests::SetUp());
			Actions = Add<DInteractionUserComponent>(*User, "Actions");
			ASSERT_TRUE(Actions->Initialize(Tags, 2, 0));
			Endpoint = Add<DInteractionComponent>(*Target, "Endpoint");
			Endpoint->Requirement.reset();
			Endpoint->Effect = [](auto&) { return true; };
		}
	};

	TEST_F(FInteractionTests, RechecksFirstBlockerAndPossession)
	{
		using enum EInteractionResult;
		auto* Self = Add<DBoxComponent>(*User, "Self");
		ASSERT_TRUE(Self->SetCollisionProfileName(CollisionProfile::WorldStatic));
		ASSERT_TRUE(Self->SetBoxHalfExtent({.1,.1,.1}));
		Self->SetWorldLocation({.5,0,0});
		Box->SetPhysicsSourceObject(Controller);
		auto Candidate = Actions->Discover();
		ASSERT_TRUE(Candidate);
		Box->SetWorldLocation({2.51,0,0});
		EXPECT_EQ(Actions->Commit(*Candidate), Interrupted);
		Box->SetWorldLocation({2.49,0,0});
		Endpoint->bEnabled = false;
		EXPECT_EQ(Actions->Commit(*Candidate), Interrupted);
		Endpoint->bEnabled = true;
		Controller->UnPossess();
		EXPECT_EQ(Actions->Commit(*Candidate), Interrupted);
		Controller->Possess(User);
		auto* Wall = World->SpawnActor<APawn>("Wall");
		auto* Blocker = Add<DBoxComponent>(*Wall, "Blocker");
		ASSERT_TRUE(Blocker->SetBoxHalfExtent({.1,.1,.1}));
		ASSERT_TRUE(Blocker->SetCollisionProfileName(CollisionProfile::WorldStatic));
		Blocker->SetWorldLocation({1,0,0});
		EXPECT_EQ(Actions->Interact(), NoTarget);
		auto* Locked = Add<DInteractionComponent>(*Wall, "Locked");
		Locked->Effect = Endpoint->Effect;
		EXPECT_EQ(Actions->Interact(), Denied);
		ASSERT_TRUE(World->DestroyActor(Wall));
		auto* Duplicate = Add<DInteractionComponent>(*Target, "Duplicate");
		EXPECT_EQ(Actions->Interact(), Denied);
		Duplicate->bEnabled = false;
		ASSERT_TRUE(Actions->Discover());
		Endpoint->DestroyComponent();
		EXPECT_EQ(Actions->Commit(*Candidate), Interrupted);
	}

	TEST_F(FInteractionTests, SuccessfulEffectSurvivesRetirementAndCollection)
	{
		TStrongObjectPtr<DWorld> KeepWorld(World);
		Endpoint->OnApplied = [] { ADD_FAILURE(); };
		Endpoint->Effect = [&](auto&) {
			EXPECT_TRUE(World->DestroyActor(Target));
			CollectGarbage(EObjectFlags::Standalone);
			return true;
		};
		EXPECT_EQ(Actions->Interact(), EInteractionResult::Applied);
	}

	TEST_F(FInteractionTests, CommitRechecksRequirementsAndStopsNotificationAfterTransfer)
	{
		auto Candidate = Actions->Discover();
		ASSERT_TRUE(Candidate);
		Endpoint->Requirement = FGameplayTagQuery{};
		EXPECT_EQ(Actions->Commit(*Candidate), EInteractionResult::Denied);
		EXPECT_FALSE(Endpoint->IsConsumed());
		Endpoint->Requirement.reset();
		Endpoint->OnApplied = [] { ADD_FAILURE(); };
		Endpoint->Effect = [&](auto&) { Controller->UnPossess(); return true; };
		EXPECT_EQ(Actions->Interact(), EInteractionResult::Applied);
		EXPECT_TRUE(Endpoint->IsConsumed());
	}

	TEST_F(FInteractionTests, ConditionsRetryAndSingleWinner)
	{
		using enum EInteractionResult;
		using Expr = FGameplayTagQueryExpression;
		auto Query = [](const auto& Dict) {
			return FGameplayTagQuery::Build(Dict, {.Operands = Expr::FTags{Dict.Find("Item.Key")}}).value();
		};
		Endpoint->Requirement = Query(Tags);
		EXPECT_EQ(Actions->Interact(), Denied);
		ASSERT_TRUE(Actions->Grant(Tags.Find("Item.Key.Brass")));
		Endpoint->Requirement = Query(Dictionary());
		EXPECT_EQ(Actions->Interact(), Denied);
		Endpoint->Requirement = Query(Tags);
		Actions->bEnabled = false;
		EXPECT_EQ(Actions->Interact(), Denied);
		Actions->bEnabled = true;
		auto* Second = World->SpawnActor<APawn>("Second");
		World->SpawnActor<AController>("Other")->Possess(Second);
		auto* Rival = Add<DInteractionUserComponent>(*Second, "Rival");
		ASSERT_TRUE(Rival->Initialize(Tags, 3, 0));
		ASSERT_TRUE(Rival->Grant(Tags.Find("Item.Key.Brass")));
		auto Pending = Rival->Discover();
		ASSERT_TRUE(Pending);
		int Attempts = 0;
		Endpoint->Effect = [&](auto&) {
			EXPECT_EQ(Actions->Interact(), Interrupted);
			return ++Attempts == 2;
		};
		Endpoint->OnApplied = [&] { EXPECT_EQ(Rival->Interact(), AlreadyUsed); };
		EXPECT_EQ(Actions->Interact(), Denied);
		EXPECT_FALSE(Endpoint->IsConsumed());
		EXPECT_EQ(Actions->Interact(), Applied);
		EXPECT_EQ(Rival->Commit(*Pending), AlreadyUsed);
		EXPECT_EQ(Attempts, 2);
	}
}
