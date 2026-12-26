#include "AbilitySystemComponent.h"

#include "Engine/World.h"
#include "InteractionComponent.h"

namespace Durin
{
	auto DAbilitySystemComponent::ValidTag(const FTimedAbilityTag& Effect) const -> bool
	{
		return std::isfinite(Effect.Seconds) && Effect.Seconds > 0 && Tags->Find(Effect.Tag.GetText()).IsValid()
			&& !Effect.Tag.MatchesTag(Tags->Find("State.Dead"));
	}

	auto DAbilitySystemComponent::Install(FTimedAbilityTag Effect) -> std::optional<FAbilityEffectHandle>
	{
		auto* World = PlayingWorld();
		if (!World || !ValidTag(Effect)) return {};
		auto& Timers = World->GetTimerManager();
		const double Now = Timers.GetGameTimeSeconds();
		const double Deadline = Now + Effect.Seconds;
		if (!std::isfinite(Deadline) || Deadline <= Now) return {};
		const auto Id = NextId++;
		auto Timer = Timers.SetTimerForObject(this, Effect.Seconds, [Id](DObject& Owner) {
			static_cast<DAbilitySystemComponent&>(Owner).Effects.erase(Id);
		});
		if (!Timer.IsValid()) return {};
		Effects.emplace(Id, FActiveTag{Effect.Tag, Deadline, Timer});
		return FAbilityEffectHandle(FObjectKey(this), Id);
	}

	auto DAbilitySystemComponent::ApplyTimedTag(FTimedAbilityTag Effect) -> std::optional<FAbilityEffectHandle>
	{
		if (bCommitting) return {};
		return Install(Effect);
	}

	auto DAbilitySystemComponent::EraseEffect(uint64 Id) -> bool
	{
		auto It = Effects.find(Id);
		if (It == Effects.end()) return false;
		if (auto* World = Session.Get()) World->GetTimerManager().ClearTimer(It->second.Timer);
		Effects.erase(It);
		return true;
	}

	auto DAbilitySystemComponent::RemoveEffect(FAbilityEffectHandle Handle) -> bool
	{
		return !bCommitting && Handle.Owner == FObjectKey(this) && EraseEffect(Handle.Id);
	}

	auto DAbilitySystemComponent::Remaining(FAbilityEffectHandle Handle) const -> double
	{
		auto* World = PlayingWorld();
		if (!World || Handle.Owner != FObjectKey(this) || !Effects.contains(Handle.Id)) return 0;
		return std::max(0., Effects.at(Handle.Id).Deadline - World->GetTimerManager().GetGameTimeSeconds());
	}

	auto DAbilitySystemComponent::GetFacts() const -> FGameplayTagContainer
	{
		FGameplayTagContainer Snapshot(Tags.value());
		auto* World = PlayingWorld();
		if (!World) return Snapshot;
		if (auto* Base = Facts.Get()) Snapshot = Base->GetFacts();
		const double Now = World->GetTimerManager().GetGameTimeSeconds();
		for (const auto& [Id, Effect] : Effects)
			if (Effect.Deadline > Now) Snapshot.AddTag(Effect.Tag);
		return Snapshot;
	}
}
