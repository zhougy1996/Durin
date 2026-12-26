#include "AbilitySystemComponent.h"

#include "Actors/Controller.h"
#include "Actors/Pawn.h"
#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HealthComponent.h"
#include "InteractionComponent.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	DAbilitySystemComponent::DAbilitySystemComponent(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		SetComponentTickEnabled(false);
	}

	auto DAbilitySystemComponent::Initialize(const FGameplayTagDictionary& Dictionary, std::span<const FAttributeSpec> Schema,
		DInteractionUserComponent* BaseFacts) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* Pawn = Cast<APawn>(GetOwner());
		if (Tags || !Pawn || !Pawn->GetLevel()
			|| !Dictionary.Find("Ability").IsValid() || !Dictionary.Find("Cooldown").IsValid()) return false;
		if (BaseFacts && (!IsValid(BaseFacts) || BaseFacts->GetOwner() != Pawn || !BaseFacts->IsInitialized()
			|| !Dictionary.SharesVocabulary(BaseFacts->GetFacts().GetDictionary()))) return false;
		FGameplayAttributes Initial;
		if (!Initial.Initialize(Dictionary, Schema)) return false;
		auto Energy = Initial.Find(Dictionary.Find("Attribute.Energy"));
		if (!Energy || Energy->Kind != EAttributeKind::Resource || Energy->Min != 0 || Energy->Max <= 0) return false;
		EnergyTag = Energy->Attribute;
		Session = Pawn->GetLevel()->GetWorld();
		if (!Session.IsValid() || Session.Get()->IsShutdownRequested()) return false;
		Tags = Dictionary;
		Facts = BaseFacts;
		Attributes = std::move(Initial);
		for (const auto& Spec : Attributes.Entries()) Published.push_back({Spec.Base, Spec.Base});
		return true;
	}

	auto DAbilitySystemComponent::PlayingWorld() const -> DWorld*
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* World = Session.Get();
		auto* Owner = GetOwner();
		if (!World || World->IsShutdownRequested() || !World->HasBegunPlay() || !IsRegistered()
			|| !HasBegunPlay() || IsEndingPlay() || IsBeingDestroyed() || !IsValid(Owner)
			|| Owner->IsBeingDestroyed() || Owner->IsEndingPlay() || !Owner->HasBegunPlay()
			|| !Owner->GetLevel() || Owner->GetLevel()->GetWorld() != World) return nullptr;
		return World;
	}

	auto DAbilitySystemComponent::Grant(const FAbilityDefinition& Definition) -> std::optional<FAbilityGrantHandle>
	{
		if (!Session.IsValid() || Session.Get()->IsShutdownRequested() || bCommitting || !Tags || !std::isfinite(Definition.Cost) || Definition.Cost < 0
			|| !Tags->Find(Definition.Ability.GetText()).GetParent().MatchesTag(Tags->Find("Ability"))
			|| !ValidTag(Definition.Cooldown) || !Definition.Cooldown.Tag.GetParent().MatchesTag(Tags->Find("Cooldown"))
			|| (Definition.Requirement && !Definition.Requirement->UsesDictionary(*Tags))) return {};
		if (auto* Tag = std::get_if<FTimedAbilityTag>(&Definition.Effect))
		{
			if (!ValidTag(*Tag)) return {};
		}
		else if (auto* Value = std::get_if<double>(&Definition.Effect))
		{
			if (!std::isfinite(*Value) || *Value <= 0) return {};
		}
		else
		{
			auto* Parameter = Attributes.Find(std::get<FGameplayTag>(Definition.Effect));
			if (!Parameter || Parameter->Kind != EAttributeKind::Parameter) return {};
		}
		for (const auto& [Id, Existing] : Grants)
			if (Existing.Ability == Definition.Ability) return {};
		const auto Id = NextId++;
		Grants.emplace(Id, Definition);
		return FAbilityGrantHandle(FObjectKey(this), Id);
	}

	auto DAbilitySystemComponent::Revoke(FAbilityGrantHandle Handle) -> bool
	{
		if (bCommitting || Handle.Owner != FObjectKey(this) || !Grants.erase(Handle.Id)) return false;
		for (const auto& [Id, Execution] : Executions)
			if (Execution.Grant == Handle.Id) return Finish(Id, true);
		return true;
	}

	auto DAbilitySystemComponent::Eligible(const FAbilityDefinition& Definition, AController* Controller) const -> EAbilityResult
	{
		using enum EAbilityResult;
		auto* World = PlayingWorld();
		auto* Pawn = Cast<APawn>(GetOwner());
		if (!World || !Pawn || !IsValid(Controller) || Controller->IsBeingDestroyed() || !Controller->HasBegunPlay()
			|| Controller->IsEndingPlay() || Controller->GetPawn() != Pawn || Pawn->GetController() != Controller
			|| !World->ContainsActor(Controller) || (!Facts.GetKey().IsNull() && (!Facts.IsValid()
				|| !Facts.Get()->IsRegistered() || Facts.Get()->IsBeingDestroyed()))) return Interrupted;
		auto Receivers = Pawn->FindComponentsByClass<DHealthComponent>();
		if (Receivers.size() > 1) return Interrupted;
		auto* Receiver = Receivers.empty() ? nullptr : Receivers.front();
		if (Receiver && Receiver->IsDead()) return Dead;
		const auto Snapshot = GetFacts();
		if (Snapshot.HasTag(Definition.Cooldown.Tag)) return Cooldown;
		if (!Attributes.CanSpend(EnergyTag, Definition.Cost)) return InsufficientEnergy;
		if (Definition.Requirement && !Definition.Requirement->Matches(Snapshot)) return Blocked;
		if (!std::holds_alternative<FTimedAbilityTag>(Definition.Effect)
			&& (!Receiver || Receiver->GetHealth() >= Receiver->GetMaxHealth() || HealAmount(Definition) <= 0)) return Ineffective;
		return Ready;
	}

	auto DAbilitySystemComponent::Check(FAbilityGrantHandle Handle) const -> EAbilityResult
	{
		if (Handle.Owner != FObjectKey(this) || !Grants.contains(Handle.Id)) return EAbilityResult::InvalidGrant;
		if (bCommitting) return EAbilityResult::Busy;
		for (const auto& [Id, Execution] : Executions)
			if (Execution.Grant == Handle.Id) return EAbilityResult::Busy;
		auto* Pawn = Cast<APawn>(GetOwner());
		return Eligible(Grants.at(Handle.Id), Pawn ? Pawn->GetController() : nullptr);
	}

	auto DAbilitySystemComponent::Begin(FAbilityGrantHandle Handle) -> std::expected<FAbilityExecutionHandle, EAbilityResult>
	{
		if (auto Result = Check(Handle); Result != EAbilityResult::Ready) return std::unexpected(Result);
		const auto Id = NextId++;
		Executions.emplace(Id, FExecution{Handle.Id, Cast<APawn>(GetOwner())->GetController()});
		return FAbilityExecutionHandle(FObjectKey(this), Id);
	}

	auto DAbilitySystemComponent::Finish(uint64 Id, bool Cancelled) -> bool
	{
		if (!Executions.erase(Id)) return false;
		if (auto Notify = OnEnded; Notify && PlayingWorld()) Notify(FAbilityExecutionHandle(FObjectKey(this), Id), Cancelled);
		return true;
	}

	auto DAbilitySystemComponent::End(FAbilityExecutionHandle Handle, bool Cancelled) -> bool
	{
		return !bCommitting && Handle.Owner == FObjectKey(this) && Finish(Handle.Id, Cancelled);
	}

	auto DAbilitySystemComponent::CancelAll() -> void
	{
		auto Pending = std::exchange(Executions, {});
		TWeakObjectPtr<DAbilitySystemComponent> Weak = this;
		for (const auto& [Id, Execution] : Pending)
		{
			if (!Weak.IsValid() || !PlayingWorld()) break;
			if (auto Notify = OnEnded) Notify(FAbilityExecutionHandle(FObjectKey(this), Id), true);
		}
	}

	auto DAbilitySystemComponent::Shutdown() -> void
	{
		if (auto* World = Session.Get()) World->GetTimerManager().ClearAllTimersForObject(this);
		Session.Reset();
		Executions.clear();
		Grants.clear();
		Effects.clear();
	}

	auto DAbilitySystemComponent::EndPlay(EEndPlayReason Reason) -> void
	{
		Shutdown();
		Super::EndPlay(Reason);
	}
}
