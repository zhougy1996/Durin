#include "AbilitySystemComponent.h"
#include "Actors/Controller.h"
#include "Actors/Pawn.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/World.h"
#include "HealthComponent.h"
#include "InteractionComponent.h"
#include "NativeDObjectTestSupport.h"
#include "NativeObjectEnvironment.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using enum EAbilityResult;
	[[maybe_unused]] auto* Environment = testing::AddGlobalTestEnvironment(new Testing::FObjectEnvironment);

	auto Dictionary() -> FGameplayTagDictionary
	{
		FGameplayTagsManager Manager;
		constexpr std::string_view Names[]{"Ability.Focus", "Ability.Mend", "Cooldown.Focus", "Cooldown.Mend",
			"State.Focused", "State.Other", "State.Dead", "Damage.Test", "Item.Key.Brass"};
		EXPECT_TRUE(Manager.RegisterNativeTags("Fixture", Names));
		return Manager.Finalize();
	}

	auto Focused(const FGameplayTagDictionary& Tags) -> FGameplayTagQuery
	{
		return FGameplayTagQuery::Build(Tags, {.Operands = FGameplayTagQueryExpression::FTags{Tags.Find("State.Focused")}}).value();
	}

	class FGameplayAbilitiesTests : public testing::Test
	{
	protected:
		FGameplayTagDictionary Tags = Dictionary();
		DWorld* World = nullptr;
		APawn* Pawn = nullptr;
		AController* Controller = nullptr;
		DHealthComponent* Health = nullptr;
		DInteractionUserComponent* User = nullptr;
		DAbilitySystemComponent* System = nullptr;
		FAbilityDefinition Focus{Tags.Find("Ability.Focus"), 20, {Tags.Find("Cooldown.Focus"), 5},
			FTimedAbilityTag{Tags.Find("State.Focused"), 3}};
		FAbilityDefinition Mend{Tags.Find("Ability.Mend"), 30, {Tags.Find("Cooldown.Mend"), 1}, 25., Focused(Tags)};

		template<class T>
		auto Add(FName Name) -> T*
		{
			return Cast<T>(Pawn->AddInstanceComponent(T::StaticClass(), Name));
		}

		auto SetUp() -> void override
		{
			World = NewObject<DWorld>();
			ASSERT_TRUE(World->InitWorld());
			Pawn = World->SpawnActor<APawn>("Avatar");
			Controller = World->SpawnActor<AController>("Controller");
			Health = Add<DHealthComponent>("Health");
			ASSERT_TRUE(Health->Initialize(100, Tags));
			User = Add<DInteractionUserComponent>("User");
			ASSERT_TRUE(User->Initialize(Tags, 3, 1));
			System = Add<DAbilitySystemComponent>("Abilities");
			ASSERT_TRUE(System->Initialize(Tags, 100, User));
			ASSERT_TRUE(World->TryStartPlay());
			Controller->Possess(Pawn);
		}

		auto TearDown() -> void override
		{
			TWeakObjectPtr<DAbilitySystemComponent> Weak = System;
			if (World->HasBegunPlay()) World->EndPlay();
			MarkObjectHierarchyAsGarbage(World);
			CollectGarbage(EObjectFlags::Standalone);
			EXPECT_FALSE(Weak.IsValid());
		}

		auto Damage(double Amount = 40) -> void
		{
			EXPECT_EQ(DHealthComponent::ApplyDamage(*Pawn, {Amount, Tags.Find("Damage.Test")}), Amount);
		}
	};

	TEST_F(FGameplayAbilitiesTests, ActivationAndExpiry)
	{
		auto F = System->Grant(Focus).value();
		auto M = System->Grant(Mend).value();
		Damage();
		EXPECT_EQ(System->Activate(M), Blocked);
		EXPECT_EQ(System->Activate(F), Committed);
		EXPECT_EQ(System->Activate(M), Committed);
		EXPECT_EQ(Health->GetHealth(), 85);
		EXPECT_EQ(System->GetEnergy(), 50);
		EXPECT_EQ(System->Activate(M), Cooldown);
		World->Tick({.DeltaSeconds = 1});
		EXPECT_EQ(System->Check(M), Ready);
		World->Tick({.DeltaSeconds = 2});
		EXPECT_EQ(System->Check(M), Blocked);
		World->Tick({.DeltaSeconds = 2});
		EXPECT_EQ(System->Check(F), Ready);
	}

	TEST_F(FGameplayAbilitiesTests, InvalidDefinitionsAndForeignHandlesFailClosed)
	{
		auto* Other = Add<DAbilitySystemComponent>("Other");
		for (double Max : {0., -1., std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
			EXPECT_FALSE(Other->Initialize(Tags, Max));
		EXPECT_FALSE(Other->Initialize(Dictionary(), 50, User));
		ASSERT_TRUE(Other->Initialize(Tags, 50));
		auto First = System->Grant(Focus).value();
		auto Foreign = Other->Grant(Focus).value();
		EXPECT_FALSE(System->Grant(Focus));
		EXPECT_EQ(System->Check(Foreign), InvalidGrant);
		auto ForeignEffect = Other->ApplyTimedTag({Tags.Find("State.Other"), 1}).value();
		EXPECT_FALSE(System->RemoveEffect(ForeignEffect));
		auto Pending = Other->Begin(Foreign).value();
		EXPECT_EQ(System->Commit(Pending), Interrupted);
		EXPECT_FALSE(System->End(Pending));
		EXPECT_FALSE(Other->Revoke(First));
		Mend.Requirement = Focused(Dictionary());
		EXPECT_FALSE(System->Grant(Mend));
		Mend.Requirement = FGameplayTagQuery{};
		EXPECT_FALSE(System->Grant(Mend));
		Mend.Requirement.reset();
		for (double Bad : {-1., std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
		{
			Mend.Cost = Bad;
			EXPECT_FALSE(System->Grant(Mend));
		}
		Mend.Cost = 0;
		Mend.Effect = 0.;
		EXPECT_FALSE(System->Grant(Mend));
		Mend.Effect = 1.;
		Mend.Cooldown.Seconds = 0;
		EXPECT_FALSE(System->Grant(Mend));
		EXPECT_FALSE(System->ApplyTimedTag({Tags.Find("State.Dead"), 1}));
		EXPECT_FALSE(System->ApplyTimedTag({{}, 1}));
		EXPECT_FALSE(System->ApplyTimedTag({Tags.Find("State.Other"), -1}));
	}

	TEST_F(FGameplayAbilitiesTests, CancellationRevokeAndTerminalCallbacks)
	{
		auto F = System->Grant(Focus).value();
		int Ends = 0;
		System->OnEnded = [&](auto Execution, bool Cancelled) {
			EXPECT_TRUE(Cancelled);
			EXPECT_FALSE(System->End(Execution));
			++Ends;
		};
		auto Pending = System->Begin(F).value();
		EXPECT_EQ(System->Check(F), Busy);
		EXPECT_TRUE(System->End(Pending, true));
		EXPECT_EQ(System->Commit(Pending), Interrupted);
		EXPECT_EQ(System->GetEnergy(), 100);
		auto Second = System->Begin(F).value();
		EXPECT_TRUE(System->Revoke(F));
		EXPECT_EQ(System->Commit(Second), Interrupted);
		auto Replacement = System->Grant(Focus).value();
		EXPECT_EQ(System->Check(F), InvalidGrant);
		System->OnCommitted = [&](auto) { EXPECT_TRUE(System->Revoke(Replacement)); };
		EXPECT_EQ(System->Activate(Replacement), Committed);
		EXPECT_EQ(Ends, 3);
		EXPECT_EQ(System->GetEnergy(), 80);
		EXPECT_EQ(System->Check(System->Grant(Focus).value()), Cooldown);
	}

	TEST_F(FGameplayAbilitiesTests, ContributionsPreserveBaseAndFollowWorldClock)
	{
		const auto Key = Tags.Find("Item.Key.Brass");
		ASSERT_TRUE(User->Grant(Key));
		auto Base = System->ApplyTimedTag({Key, 2}).value();
		auto First = System->ApplyTimedTag({Tags.Find("State.Focused"), 1}).value();
		auto Second = System->ApplyTimedTag({Tags.Find("State.Focused"), 2}).value();
		auto Sibling = System->ApplyTimedTag({Tags.Find("State.Other"), 3}).value();
		EXPECT_TRUE(System->RemoveEffect(Base));
		EXPECT_TRUE(System->GetFacts().HasTag(Key));
		EXPECT_FALSE(User->GetFacts().HasTag(Tags.Find("State")));
		World->SetPaused(true);
		World->Tick({.DeltaSeconds = 1});
		EXPECT_EQ(System->Remaining(First), 1);
		ASSERT_TRUE(World->SetTimeScale(.5f));
		World->RequestSingleStep();
		World->Tick({.DeltaSeconds = 2});
		EXPECT_EQ(System->Remaining(First), 0);
		EXPECT_FALSE(System->RemoveEffect(First));
		World->SetPaused(false);
		ASSERT_TRUE(World->SetTimeScale(0));
		World->Tick({.DeltaSeconds = 5});
		EXPECT_EQ(System->Remaining(Second), 1);
		EXPECT_TRUE(System->GetFacts().HasTag(Tags.Find("State.Focused")));
		EXPECT_TRUE(System->RemoveEffect(Second));
		EXPECT_FALSE(System->GetFacts().HasTag(Tags.Find("State.Focused")));
		EXPECT_TRUE(System->GetFacts().HasTag(Tags.Find("State")));
		EXPECT_TRUE(System->RemoveEffect(Sibling));
		EXPECT_FALSE(System->GetFacts().HasTag(Tags.Find("State")));
	}

	TEST_F(FGameplayAbilitiesTests, ExactDeadlineAllowsReplacementBeforeOldDispatch)
	{
		const auto Tag = Tags.Find("Cooldown.Focus");
		auto F = System->Grant(Focus).value();
		bool Checked = false;
		World->GetTimerManager().SetTimer(1, [&] {
			EXPECT_EQ(System->Check(F), Ready);
			EXPECT_EQ(System->Activate(F), Committed);
			Checked = true;
		});
		ASSERT_TRUE(System->ApplyTimedTag({Tag, 1}));
		World->Tick({.DeltaSeconds = 1});
		EXPECT_TRUE(Checked);
		EXPECT_EQ(System->Check(F), Cooldown);
	}

	TEST_F(FGameplayAbilitiesTests, CommitRechecksControllerEnergyAndTags)
	{
		Focus.Cost = 100;
		Mend.Requirement.reset();
		Damage();
		auto F = System->Grant(Focus).value();
		auto M = System->Grant(Mend).value();
		auto Lost = System->Begin(M).value();
		Controller->UnPossess();
		EXPECT_EQ(System->Commit(Lost), Interrupted);
		Controller->Possess(Pawn);
		auto Pending = System->Begin(M).value();
		ASSERT_TRUE(System->ApplyTimedTag({Mend.Cooldown.Tag, 1}));
		EXPECT_EQ(System->Commit(Pending), Cooldown);
		World->Tick({.DeltaSeconds = 1});
		auto Unfunded = System->Begin(M).value();
		EXPECT_EQ(System->Activate(F), Committed);
		EXPECT_EQ(System->Commit(Unfunded), InsufficientEnergy);
		EXPECT_EQ(System->GetEnergy(), 0);
		EXPECT_EQ(Health->GetHealth(), 60);
	}

	TEST_F(FGameplayAbilitiesTests, ZeroCostSharedCooldownAndLostRequirement)
	{
		Focus.Cost = 0;
		Mend.Cooldown = Focus.Cooldown;
		Damage();
		auto F = System->Grant(Focus).value();
		auto M = System->Grant(Mend).value();
		auto Effect = System->ApplyTimedTag({Tags.Find("State.Focused"), 2}).value();
		auto Pending = System->Begin(M).value();
		ASSERT_TRUE(System->RemoveEffect(Effect));
		EXPECT_EQ(System->Commit(Pending), Blocked);
		EXPECT_EQ(System->Activate(F), Committed);
		EXPECT_EQ(System->GetEnergy(), 100);
		EXPECT_EQ(System->Check(M), Cooldown);
	}

	TEST_F(FGameplayAbilitiesTests, FailedSecondTimerReleasesCooldown)
	{
		World->Tick({.DeltaSeconds = 1});
		Focus.Effect = FTimedAbilityTag{Tags.Find("State.Focused"), std::numeric_limits<double>::min()};
		auto F = System->Grant(Focus).value();
		EXPECT_EQ(System->Activate(F), Interrupted);
		EXPECT_EQ(System->GetEnergy(), 100);
		EXPECT_EQ(System->Check(F), Ready);
		EXPECT_TRUE(System->GetFacts().GetExplicitTags().empty());
	}

	TEST_F(FGameplayAbilitiesTests, RejectedHealRollsBackAndSuccessfulHealPublishesOnce)
	{
		Mend.Requirement.reset();
		auto M = System->Grant(Mend).value();
		EXPECT_EQ(System->Activate(M), Ineffective);
		Health->OnChanged = [&](const auto&) { EXPECT_EQ(System->Activate(M), Ineffective); };
		Damage(5);
		EXPECT_EQ(System->GetEnergy(), 100);
		EXPECT_EQ(System->Check(M), Ready);
		std::string Order;
		Health->OnChanged = [&](const auto&) {
			Order += "H";
			EXPECT_EQ(System->GetEnergy(), 70);
			EXPECT_TRUE(System->GetFacts().HasTag(Mend.Cooldown.Tag));
			EXPECT_EQ(System->Activate(M), Busy);
		};
		System->OnCommitted = [&](auto) { Order += "C"; };
		System->OnEnded = [&](auto, bool Cancelled) { EXPECT_FALSE(Cancelled); Order += "E"; };
		EXPECT_EQ(System->Activate(M), Committed);
		EXPECT_EQ(Order, "HCE");
		EXPECT_EQ(Health->GetHealth(), 100);
	}

	TEST_F(FGameplayAbilitiesTests, FullHealthDeathAndAmbiguousReceiverInterruptCommit)
	{
		Mend.Requirement.reset();
		auto M = System->Grant(Mend).value();
		Damage();
		auto Pending = System->Begin(M).value();
		EXPECT_EQ(DHealthComponent::Heal(*Pawn, 40), 40);
		EXPECT_EQ(System->Commit(Pending), Ineffective);
		Damage();
		Pending = System->Begin(M).value();
		auto* Extra = Add<DHealthComponent>("Duplicate");
		EXPECT_EQ(System->Commit(Pending), Interrupted);
		Extra->DestroyComponent();
		Pending = System->Begin(M).value();
		Damage(60);
		EXPECT_EQ(System->Commit(Pending), Dead);
		EXPECT_EQ(System->GetEnergy(), 100);
	}

	TEST_F(FGameplayAbilitiesTests, RetirementDuringSuccessfulHealKeepsValueResult)
	{
		TStrongObjectPtr<DWorld> Keep(World);
		Mend.Requirement.reset();
		Damage();
		auto M = System->Grant(Mend).value();
		System->OnCommitted = [](auto) { ADD_FAILURE(); };
		TWeakObjectPtr<DAbilitySystemComponent> Weak = System;
		Health->OnChanged = [&](const auto&) {
			EXPECT_TRUE(World->DestroyActor(Pawn));
			System = nullptr;
			CollectGarbage(EObjectFlags::Standalone);
		};
		auto* Original = System;
		EXPECT_EQ(Original->Activate(M), Committed);
		EXPECT_FALSE(Weak.IsValid());
	}

	TEST_F(FGameplayAbilitiesTests, WorldShutdownDuringDeliveryRetiresAllWork)
	{
		Mend.Requirement.reset();
		Damage();
		auto M = System->Grant(Mend).value();
		Health->OnChanged = [&](const auto&) { World->EndPlay(); };
		System->OnCommitted = [](auto) { ADD_FAILURE(); };
		EXPECT_EQ(System->Activate(M), Committed);
		EXPECT_EQ(System->Check(M), InvalidGrant);
		EXPECT_FALSE(System->ApplyTimedTag({Tags.Find("State.Other"), 1}));
	}

	TEST_F(FGameplayAbilitiesTests, ThrowingObserverCannotLeaveCommitLocked)
	{
		Mend.Requirement.reset();
		Damage();
		auto M = System->Grant(Mend).value();
		Health->OnChanged = [](const auto&) { throw std::runtime_error("observer"); };
		EXPECT_THROW(System->Activate(M), std::runtime_error);
		EXPECT_EQ(System->GetEnergy(), 70);
		EXPECT_EQ(Health->GetHealth(), 85);
		EXPECT_EQ(System->Check(M), Cooldown);
		World->Tick({.DeltaSeconds = 1});
		EXPECT_EQ(System->Check(M), Ready);
	}
}
