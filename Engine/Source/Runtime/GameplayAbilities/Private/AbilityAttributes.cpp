#include "AbilitySystemComponent.h"

#include "Engine/World.h"

namespace Durin
{
	auto DAbilitySystemComponent::Groups(double Now, uint64 Increment) const -> std::vector<FModifierGroup>
	{
		std::vector<FModifierGroup> Result;
		for (const auto& [Id, Active] : Effects)
			if (Active.Deadline > Now && !Active.Definition.Modifiers.empty())
				Result.push_back({Active.Definition.Modifiers, Active.Count + (Id == Increment ? 1u : 0u)});
		return Result;
	}

	auto DAbilitySystemComponent::GetEnergy() const -> double
	{
		const auto* Resource = Attributes.Find(EnergyTag);
		return Resource ? Resource->Base : 0;
	}

	auto DAbilitySystemComponent::ReadAttribute(FGameplayTag Attribute) const -> std::optional<FAttributeValue>
	{
		auto* World = PlayingWorld();
		if (!World) return {};
		return Attributes.Evaluate(Attribute, Groups(World->GetTimerManager().GetGameTimeSeconds()));
	}

	auto DAbilitySystemComponent::AdjustBase(FGameplayTag Attribute, double Delta) -> std::optional<FAttributeAdjustment>
	{
		auto* World = PlayingWorld();
		if (!World || bCommitting) return {};
		auto Change = Attributes.Adjust(Attribute, Delta, Groups(World->GetTimerManager().GetGameTimeSeconds()));
		if (!Change) return {};
		Publish(EAttributeReason::Instant);
		return FAttributeAdjustment{Delta, *Change};
	}

	auto DAbilitySystemComponent::Publish(EAttributeReason Reason, std::optional<FAbilityEffectHandle> Handle,
		uint32 PreviousCount, uint32 NewCount) -> void
	{
		auto* World = PlayingWorld();
		if (!World) return;
		const auto Active = Groups(World->GetTimerManager().GetGameTimeSeconds());
		std::vector<FAttributeChange> Events;
		for (size_t I = 0; I < Published.size(); ++I)
		{
			const auto& Spec = Attributes.Entries()[I];
			const auto Value = Attributes.Evaluate(Spec.Attribute, Active).value();
			if (Published[I] == Value) continue;
			// An unrelated write can observe an expiry before its timer runs.
			const bool Expired = Value.Base == Published[I].Base
				&& (Reason == EAttributeReason::Periodic || Reason == EAttributeReason::Cost || Reason == EAttributeReason::Instant);
			Events.push_back({Spec.Attribute, Published[I], Value, Expired ? EAttributeReason::Expired : Reason,
				Expired ? std::nullopt : Handle});
			Published[I] = Value;
		}

		TWeakObjectPtr<DAbilitySystemComponent> Weak = this;
		bCommitting = true;
		try
		{
			for (const auto& Event : Events)
			{
				if (auto Notify = OnAttributeChanged) Notify(Event);
				if (!Weak.IsValid()) return;
				if (!PlayingWorld()) break;
			}
			if (PreviousCount != NewCount && PlayingWorld())
				if (auto Notify = OnStackChanged) Notify(*Handle, PreviousCount, NewCount);
		}
		catch (...)
		{
			if (Weak.IsValid()) bCommitting = false;
			throw;
		}
		if (Weak.IsValid()) bCommitting = false;
	}
}
