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

	auto DAbilitySystemComponent::RegisterEffect(const FGameplayEffectDefinition& Def) -> bool
	{
		if (!Session.IsValid() || bCommitting || !Tags || !std::isfinite(Def.Duration) || Def.Duration <= 0
			|| !Tags->Find(Def.Identity.GetText()).GetParent().MatchesTag(Tags->Find("Effect"))) return false;
		for (const auto& Known : Definitions)
			if (Known.Identity == Def.Identity) return false;
		for (const auto& Tag : Def.GrantedTags)
			if (!ValidTag({Tag, Def.Duration})) return false;
		if (Def.Pulse)
		{
			const auto& Pulse = *Def.Pulse;
			const auto* Spec = Attributes.Find(Pulse.Attribute);
			if (!Spec || Spec->Kind != EAttributeKind::Resource || !Def.Modifiers.empty()
				|| !std::isfinite(Pulse.Period) || Pulse.Period <= 0 || Pulse.Period >= Def.Duration
				|| !std::isfinite(Pulse.Delta * std::max(1u, Def.StackLimit)) || Pulse.Delta == 0) return false;
		}
		else if (Def.Modifiers.empty() && Def.GrantedTags.empty()) return false;
		const FModifierGroup Group{Def.Modifiers, 1};
		for (const auto& Mod : Def.Modifiers)
			if (!Attributes.Evaluate(Mod.Attribute, {&Group, 1})) return false;
		Definitions.push_back(Def);
		return true;
	}

	auto DAbilitySystemComponent::Install(FTimedAbilityTag Effect) -> std::optional<FAbilityEffectHandle>
	{
		if (!Tags || !ValidTag(Effect)) return {};
		return StartEffect({.Duration = Effect.Seconds, .GrantedTags = {Effect.Tag}});
	}

	auto DAbilitySystemComponent::ApplyTimedTag(FTimedAbilityTag Effect) -> std::optional<FAbilityEffectHandle>
	{
		if (bCommitting) return {};
		return Install(Effect);
	}

	auto DAbilitySystemComponent::ApplyEffect(FGameplayTag Identity) -> std::optional<FAbilityEffectHandle>
	{
		if (bCommitting) return {};
		for (const auto& Def : Definitions)
			if (Def.Identity == Identity) return StartEffect(Def);
		return {};
	}

	auto DAbilitySystemComponent::StartEffect(const FGameplayEffectDefinition& Def) -> std::optional<FAbilityEffectHandle>
	{
		auto* World = PlayingWorld();
		if (!World) return {};
		auto& Timers = World->GetTimerManager();
		const double Now = Timers.GetGameTimeSeconds();
		const double Deadline = Now + Def.Duration;
		if (!std::isfinite(Deadline) || Deadline <= Now) return {};

		auto Existing = Effects.end();
		if (Def.StackLimit)
		{
			Existing = std::find_if(Effects.begin(), Effects.end(), [&](const auto& Pair) {
				return Pair.second.Deadline > Now && Pair.second.Definition.Identity == Def.Identity;
			});
		}
		const bool Refresh = Existing != Effects.end();
		const uint32 Previous = Refresh ? Existing->second.Count : 0;
		if (Refresh && Previous >= Def.StackLimit) return {};
		const uint64 Id = Refresh ? Existing->first : NextId++;
		const uint64 Revision = Refresh ? Existing->second.Revision + 1 : 1;
		if (!Def.Modifiers.empty())
		{
			// Validate the prospective group in its original application order.
			auto Candidate = Groups(Now, Refresh ? Id : 0);
			if (!Refresh) Candidate.push_back({Def.Modifiers, 1});
			for (const auto& Mod : Def.Modifiers)
				if (!Attributes.Evaluate(Mod.Attribute, Candidate)) return {};
		}
		auto Expiry = Timers.SetTimerForObject(this, Def.Duration, [Id, Revision](DObject& Owner) {
			static_cast<DAbilitySystemComponent&>(Owner).Expire(Id, Revision);
		});
		if (Refresh)
		{
			if (!Existing->second.Refresh(Timers, Expiry, Deadline)) return {};
		}
		else
		{
			if (!Expiry.IsValid()) return {};
			FTimerHandle Periodic;
			if (Def.Pulse)
			{
				const double Period = Def.Pulse->Period;
				if (Now + Period > Now && Now + Period < Deadline)
					Periodic = Timers.SetTimerForObject(this, Period, [Id](DObject& Owner) {
						static_cast<DAbilitySystemComponent&>(Owner).Pulse(Id);
					}, Period);
				if (!Periodic.IsValid())
				{
					Timers.ClearTimer(Expiry);
					return {};
				}
			}
			Effects.emplace(Id, FActiveEffect{Def, 1, Revision, Deadline, Expiry, Periodic});
		}
		FAbilityEffectHandle Handle(FObjectKey(this), Id);
		// Anonymous tags include provisional cooldowns and have no numeric events.
		if (Def.Identity.IsValid()) Publish(EAttributeReason::Applied, Handle, Previous, Previous + 1);
		return Handle;
	}

	auto DAbilitySystemComponent::Pulse(uint64 Id) -> void
	{
		auto* World = PlayingWorld();
		if (!World || bCommitting) return;
		auto It = Effects.find(Id);
		if (It == Effects.end() || It->second.Deadline <= World->GetTimerManager().GetGameTimeSeconds()) return;
		const auto& Pulse = *It->second.Definition.Pulse;
		if (Attributes.Adjust(Pulse.Attribute, Pulse.Delta * It->second.Count))
			Publish(EAttributeReason::Periodic, FAbilityEffectHandle(FObjectKey(this), Id));
	}

	auto DAbilitySystemComponent::Expire(uint64 Id, uint64 Revision) -> void
	{
		auto It = Effects.find(Id);
		if (It == Effects.end() || It->second.Revision != Revision) return;
		const auto Count = It->second.Count;
		const bool Named = It->second.Definition.Identity.IsValid();
		EraseEffect(Id);
		if (Named && PlayingWorld()) Publish(EAttributeReason::Expired, FAbilityEffectHandle(FObjectKey(this), Id), Count, 0);
	}

	auto DAbilitySystemComponent::EraseEffect(uint64 Id) -> bool
	{
		auto It = Effects.find(Id);
		if (It == Effects.end()) return false;
		if (auto* World = Session.Get())
		{
			auto& Timers = World->GetTimerManager();
			Timers.ClearTimer(It->second.Expiry);
			Timers.ClearTimer(It->second.Pulse);
		}
		Effects.erase(It);
		return true;
	}

	auto DAbilitySystemComponent::StackCount(FAbilityEffectHandle Handle) const -> uint32
	{
		return Remaining(Handle) > 0 ? Effects.at(Handle.Id).Count : 0;
	}

	auto DAbilitySystemComponent::RemoveStack(FAbilityEffectHandle Handle) -> bool
	{
		if (bCommitting) return false;
		const auto Count = StackCount(Handle);
		if (Count <= 1) return RemoveEffect(Handle);
		--Effects.at(Handle.Id).Count;
		Publish(EAttributeReason::Removed, Handle, Count, Count - 1);
		return true;
	}

	auto DAbilitySystemComponent::RemoveEffect(FAbilityEffectHandle Handle) -> bool
	{
		if (bCommitting) return false;
		const auto Count = StackCount(Handle);
		if (!Count) return false;
		const bool Named = Effects.at(Handle.Id).Definition.Identity.IsValid();
		EraseEffect(Handle.Id);
		if (Named) Publish(EAttributeReason::Removed, Handle, Count, 0);
		return true;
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
			if (Effect.Deadline > Now)
				for (const auto& Tag : Effect.Definition.GrantedTags) Snapshot.AddTag(Tag);
		return Snapshot;
	}
}
