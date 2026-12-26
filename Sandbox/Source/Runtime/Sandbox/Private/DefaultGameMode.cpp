#include "DefaultGameMode.h"

#include "DefaultPlayerController.h"
#include "PlayerPawn.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HealthComponent.h"
#include "InteractionComponent.h"
#include "Logging/LogMacros.h"
#include "SandboxGameplayTuning.h"

namespace Durin::Sandbox
{
	static auto BuildTags() -> FGameplayTagDictionary
	{
		FGameplayTagsManager Manager;
		constexpr std::string_view Names[]{"Item.Key.Brass", "State.Dead", "Damage.Environment", "Damage.Impact",
			"Ability.Focus", "Ability.Mend", "State.Focused", "Cooldown.Focus", "Cooldown.Mend",
			"Attribute.Energy", "Attribute.MendPower", "Effect.MendBonus", "Effect.EnergyRecovery"};
		require(Manager.RegisterNativeTags("Sandbox", Names));
		return Manager.Finalize();
	}

	ADefaultGameMode::ADefaultGameMode(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer), Tags(BuildTags())
	{
	}

	auto ADefaultGameMode::GetPlayerControllerClass() const -> DClass*
	{
		return ADefaultPlayerController::StaticClass();
	}

	auto ADefaultGameMode::GetDefaultPawnClass() const -> DClass*
	{
		return APlayerPawn::StaticClass();
	}

	auto ADefaultGameMode::ConfigureInteraction(DInteractionComponent& Target, EInteractionKind Kind) const -> void
	{
		Target.Requirement.reset();
		Target.bOneShot = Kind != EInteractionKind::Hazard;
		switch (Kind)
		{
		case EInteractionKind::BrassKey:
			Target.Effect = [Key = Tags.Find("Item.Key.Brass")](auto& User) { return User.Grant(Key); };
			break;
		case EInteractionKind::Switch:
		{
			using Expr = FGameplayTagQueryExpression;
			Target.Requirement = FGameplayTagQuery::Build(Tags, {.Op = EGameplayTagQueryOp::All,
				.Operands = Expr::FChildren{
					{.Operands = Expr::FTags{Tags.Find("Item.Key")}},
					{.Op = EGameplayTagQueryOp::None, .Operands = Expr::FTags{Tags.Find("State.Dead")}}}}).value();
			Target.Effect = [](auto&) { return true; };
			break;
		}
		case EInteractionKind::Hazard:
			Target.Effect = [Request = FDamageRequest{GameplayTuning::HazardDamage, Tags.Find("Damage.Environment"),
				nullptr, Target.GetOwner()}](auto& User) {
				return DHealthComponent::ApplyDamage(*User.GetOwner(), Request) > 0;
			};
			break;
		case EInteractionKind::HealthPickup:
			Target.Effect = [](auto& User) {
				return DHealthComponent::Heal(*User.GetOwner(), GameplayTuning::PickupHealth) > 0;
			};
			break;
		}
	}

	auto ADefaultGameMode::ScheduleRespawn(APlayerPawn& Pawn) -> void
	{
		auto* World = GetLevel()->GetWorld();
		auto* Controller = World->GetLocalPlayerController();
		if (!Controller || Controller->GetPawn() != &Pawn || !Pawn.GetHealthComponent()->IsDead()) return;
		auto& Timers = World->GetTimerManager();
		Timers.ClearTimer(Respawn);
		Respawn = Timers.SetTimerForObject(this, GameplayTuning::RespawnDelay,
			[Player = TWeakObjectPtr<APlayerController>(Controller), Defeated = TWeakObjectPtr<APlayerPawn>(&Pawn)](DObject& Owner) {
				auto& Mode = static_cast<ADefaultGameMode&>(Owner);
				auto* World = Mode.GetLevel()->GetWorld();
				auto* Controller = Player.Get();
				auto* Pawn = Defeated.Get();
				if (!World->HasBegunPlay() || World->IsShutdownRequested() || World->GetGameMode() != &Mode
					|| !Controller || World->GetLocalPlayerController() != Controller || !Pawn
					|| Controller->GetPawn() != Pawn || Pawn->GetController() != Controller
					|| !Pawn->GetHealthComponent()->IsDead() || !World->DestroyActor(Pawn)) return;
				if (World->IsShutdownRequested() || World->GetGameMode() != &Mode || !Player.IsValid()
					|| Controller->GetPawn() || World->GetLocalPlayerController() != Controller) return;
				if (auto Result = Mode.RestartPlayer(Controller); !Result)
					DURIN_WARN("Sandbox respawn failed: {}", Result.error());
			});
	}

	auto ADefaultGameMode::EndPlay(EEndPlayReason Reason) -> void
	{
		GetLevel()->GetWorld()->GetTimerManager().ClearTimer(Respawn);
		Super::EndPlay(Reason);
	}
}
