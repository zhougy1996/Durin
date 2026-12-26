#include "WorldTestSupport.h"

#include "Actors/GameState.h"
#include "Actors/PlayerState.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"

namespace
{
	using namespace Durin;

	class FGameplayStateTests : public testing::Test
	{
	protected:
		void SetUp() override
		{
			World.Reset(CreateWorld());
			State = World->SpawnActor<AGameState>();
			Player = World->SpawnActor<APlayerState>();
			ASSERT_NE(State, nullptr);
			ASSERT_NE(Player, nullptr);
		}

		void TearDown() override
		{
			World.Reset();
			CollectGarbage(EObjectFlags::Standalone);
		}

		TStrongObjectPtr<DWorld> World;
		AGameState* State = nullptr;
		APlayerState* Player = nullptr;
	};

	TEST_F(FGameplayStateTests, AdmissionPreservesJoinOrderAndRejectsDuplicateMembership)
	{
		EXPECT_FALSE(State->IsActorTickEnabled());
		EXPECT_FALSE(Player->IsActorTickEnabled());
		EXPECT_TRUE(Player->GetPlayerId().IsNull());
		auto* Other = World->SpawnActor<APlayerState>();
		auto* SecondRoster = World->SpawnActor<AGameState>();
		ASSERT_NE(Other, nullptr);
		ASSERT_NE(SecondRoster, nullptr);
		ASSERT_TRUE(State->AddPlayerState(Player));
		const auto Id = Player->GetPlayerId();
		EXPECT_FALSE(Id.IsNull());
		ASSERT_TRUE(State->AddPlayerState(Other));
		EXPECT_NE(Id, Other->GetPlayerId());
		EXPECT_FALSE(State->AddPlayerState(nullptr));
		EXPECT_FALSE(State->AddPlayerState(Player));
		EXPECT_FALSE(SecondRoster->AddPlayerState(Player));
		EXPECT_FALSE(SecondRoster->RemovePlayerState(Player));
		EXPECT_TRUE(SecondRoster->GetPlayerArray().empty());
		ASSERT_EQ(State->GetPlayerArray().size(), 2u);
		EXPECT_EQ(State->GetPlayerArray()[0].Get(), Player);
		EXPECT_EQ(State->GetPlayerArray()[1].Get(), Other);

		ASSERT_TRUE(State->RemovePlayerState(Player));
		EXPECT_FALSE(State->RemovePlayerState(Player));
		EXPECT_TRUE(Player->GetPlayerId().IsNull());
		ASSERT_TRUE(State->AddPlayerState(Player));
		EXPECT_EQ(Player->GetPlayerId(), Id);
		ASSERT_EQ(State->GetPlayerArray().size(), 2u);
		EXPECT_EQ(State->GetPlayerArray()[0].Get(), Other);
		EXPECT_EQ(State->GetPlayerArray()[1].Get(), Player);
	}

	TEST_F(FGameplayStateTests, PendingKillBlocksAdmissionBeforeLevelRemoval)
	{
		Player->MarkAsGarbage();
		EXPECT_FALSE(State->AddPlayerState(Player));
		Player->ClearGarbage();
		EXPECT_TRUE(State->GetPlayerArray().empty());
		EXPECT_TRUE(Player->GetPlayerId().IsNull());
		EXPECT_TRUE(State->AddPlayerState(Player));
	}

	TEST_F(FGameplayStateTests, WorldsRejectForeignPlayersAndKeepIndependentScores)
	{
		TStrongObjectPtr<DWorld> OtherWorld(CreateWorld());
		auto* OtherState = OtherWorld->SpawnActor<AGameState>();
		auto* Other = OtherWorld->SpawnActor<APlayerState>();
		ASSERT_NE(OtherState, nullptr);
		ASSERT_NE(Other, nullptr);
		EXPECT_FALSE(State->AddPlayerState(Other));
		EXPECT_TRUE(State->GetPlayerArray().empty());
		ASSERT_TRUE(OtherState->AddPlayerState(Other));
		ASSERT_TRUE(State->AddPlayerState(Player));
		EXPECT_DOUBLE_EQ(Player->GetScore(), 0.0);
		ASSERT_TRUE(Player->SetScore(-3.5));
		EXPECT_FALSE(Player->SetScore(std::numeric_limits<double>::infinity()));
		EXPECT_FALSE(Player->SetScore(std::numeric_limits<double>::quiet_NaN()));
		EXPECT_DOUBLE_EQ(Player->GetScore(), -3.5);
		EXPECT_DOUBLE_EQ(Other->GetScore(), 0.0);
		EXPECT_NE(Player->GetPlayerId(), Other->GetPlayerId());
	}

	TEST_F(FGameplayStateTests, DestructionBeforeBeginPlayReleasesBothSidesAcrossCollection)
	{
		ASSERT_TRUE(State->AddPlayerState(Player));
		const TWeakObjectPtr<APlayerState> OldPlayer(Player);
		ASSERT_TRUE(World->DestroyActor(Player));
		EXPECT_TRUE(State->GetPlayerArray().empty());
		EXPECT_FALSE(State->AddPlayerState(Player));
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_FALSE(OldPlayer.IsValid());

		auto* Replacement = World->SpawnActor<APlayerState>();
		ASSERT_NE(Replacement, nullptr);
		ASSERT_TRUE(State->AddPlayerState(Replacement));
		const TWeakObjectPtr<AGameState> OldState(State);
		ASSERT_TRUE(World->DestroyActor(State));
		EXPECT_TRUE(Replacement->GetPlayerId().IsNull());
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_FALSE(OldState.IsValid());
		auto* Next = World->SpawnActor<AGameState>();
		ASSERT_NE(Next, nullptr);
		EXPECT_TRUE(Next->AddPlayerState(Replacement));
	}

	TEST_F(FGameplayStateTests, EndPlayClearsMembershipAndClosesAdmission)
	{
		ASSERT_TRUE(World->TryStartPlay());
		ASSERT_TRUE(State->AddPlayerState(Player));
		World->EndPlay();
		EXPECT_TRUE(State->GetPlayerArray().empty());
		EXPECT_TRUE(Player->GetPlayerId().IsNull());
		EXPECT_FALSE(State->AddPlayerState(Player));
	}
}

TEST(FGameplaySessionTests, LocalStateSurvivesFailedRestartRetryAndPossessionTransfer)
{
	using namespace Durin;
	TStrongObjectPtr<DWorld> World(CreateWorld());
	auto* Start = World->SpawnActor<APlayerStart>();
	ASSERT_NE(Start, nullptr);
	ASSERT_TRUE(World->TryStartPlay(AGameMode::StaticClass()));
	auto* Mode = World->GetGameMode();
	auto* State = World->GetGameState();
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(Mode && State && Controller);
	auto* Player = Controller->GetPlayerState();
	ASSERT_NE(Player, nullptr);
	const auto Id = Player->GetPlayerId();
	ASSERT_FALSE(Id.IsNull());
	ASSERT_TRUE(Player->SetScore(42.5));
	auto CheckPlayer = [&] {
		EXPECT_EQ(Controller->GetPlayerState(), Player);
		EXPECT_EQ(Player->GetPlayerId(), Id);
		EXPECT_DOUBLE_EQ(Player->GetScore(), 42.5);
		ASSERT_EQ(State->GetPlayerArray().size(), 1u);
		EXPECT_EQ(State->GetPlayerArray().front().Get(), Player);
	};

	auto* Initial = Controller->GetPawn();
	ASSERT_NE(Initial, nullptr);
	ASSERT_TRUE(Mode->RestartPlayer(Controller));
	EXPECT_EQ(Controller->GetPawn(), Initial);
	CheckPlayer();
	ASSERT_TRUE(World->DestroyActor(Initial));
	CheckPlayer();
	ASSERT_TRUE(World->DestroyActor(Start));
	ASSERT_FALSE(Mode->RestartPlayer(Controller));
	EXPECT_EQ(Controller->GetPawn(), nullptr);
	CheckPlayer();
	ASSERT_TRUE(World->SpawnActor<APlayerStart>());
	ASSERT_TRUE(Mode->RestartPlayer(Controller));
	auto* Replacement = Controller->GetPawn();
	ASSERT_NE(Replacement, nullptr);
	CheckPlayer();

	auto* Other = World->SpawnActor<APlayerController>();
	ASSERT_TRUE(Other);
	Other->Possess(Replacement);
	EXPECT_EQ(Controller->GetPawn(), nullptr);
	EXPECT_EQ(Other->GetPawn(), Replacement);
	EXPECT_EQ(Other->GetPlayerState(), nullptr);
	CheckPlayer();
	Controller->Possess(Replacement);
	EXPECT_EQ(Controller->GetPawn(), Replacement);
	EXPECT_EQ(Other->GetPlayerState(), nullptr);
	CheckPlayer();
	World->EndPlay();
	World.Reset();
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FGameplaySessionTests, DestroyedRolesStayDetachedAndFreshWorldStartsWithNewIdentity)
{
	using namespace Durin;
	TStrongObjectPtr<DWorld> World(CreateWorld());
	ASSERT_TRUE(World->SpawnActor<APlayerStart>());
	ASSERT_TRUE(World->TryStartPlay(AGameMode::StaticClass()));
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(Controller);
	auto* Player = Controller->GetPlayerState();
	ASSERT_TRUE(Player);
	const auto Id = Player->GetPlayerId();
	ASSERT_TRUE(Player->SetScore(99.0));
	const TWeakObjectPtr<AGameState> Previous(World->GetGameState());
	ASSERT_TRUE(World->DestroyActor(Previous.Get()));
	EXPECT_EQ(World->GetGameState(), nullptr);
	EXPECT_EQ(Controller->GetPlayerState(), nullptr);
	EXPECT_TRUE(Player->GetPlayerId().IsNull());
	World->EndPlay();
	World.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Previous.IsValid());
	EXPECT_EQ(Id.ResolveObjectPtr(), nullptr);

	World.Reset(CreateWorld());
	ASSERT_TRUE(World->SpawnActor<APlayerStart>());
	ASSERT_TRUE(World->TryStartPlay(AGameMode::StaticClass()));
	auto* State = World->GetGameState();
	auto* Next = World->GetLocalPlayerController();
	ASSERT_TRUE(State && Next && Next->GetPlayerState());
	EXPECT_NE(Next->GetPlayerState()->GetPlayerId(), Id);
	EXPECT_DOUBLE_EQ(Next->GetPlayerState()->GetScore(), 0.0);
	ASSERT_EQ(State->GetPlayerArray().size(), 1u);
	ASSERT_TRUE(World->DestroyActor(Next->GetPlayerState()));
	EXPECT_EQ(Next->GetPlayerState(), nullptr);
	EXPECT_TRUE(State->GetPlayerArray().empty());
	World->EndPlay();
	World.Reset();
	CollectGarbage(EObjectFlags::Standalone);
}
