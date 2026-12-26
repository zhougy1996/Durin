#include "AbilitySystemComponent.h"

#include "Actors/Controller.h"
#include "Actors/Pawn.h"
#include "HealthComponent.h"

namespace Durin
{
	auto DAbilitySystemComponent::Commit(FAbilityExecutionHandle Handle) -> EAbilityResult
	{
		using enum EAbilityResult;
		if (bCommitting) return Busy;
		if (Handle.Owner != FObjectKey(this) || !Executions.contains(Handle.Id)) return Interrupted;
		const auto Execution = Executions.at(Handle.Id);
		if (Execution.Committed) return Busy;
		const auto Definition = Grants.at(Execution.Grant);
		if (auto Result = Eligible(Definition, Execution.Controller.Get()); Result != Ready)
		{
			Finish(Handle.Id, true);
			return Result;
		}

		// No callbacks occur until all fallible timer registrations have succeeded.
		auto CooldownEffect = Install(Definition.Cooldown);
		auto* Tag = std::get_if<FTimedAbilityTag>(&Definition.Effect);
		if (!CooldownEffect || (Tag && !Install(*Tag)))
		{
			if (CooldownEffect) EraseEffect(CooldownEffect->Id);
			Finish(Handle.Id, true);
			return Interrupted;
		}

		const double Before = Energy;
		Energy -= Definition.Cost;
		Executions.at(Handle.Id).Committed = true;
		TWeakObjectPtr<DAbilitySystemComponent> Weak = this;
		if (!Tag)
		{
			bCommitting = true;
			double Restored;
			try
			{
				Restored = DHealthComponent::Heal(*GetOwner(), std::get<double>(Definition.Effect));
			}
			catch (...)
			{
				// Health observers run after mutation. Never refund a delivered heal.
				if (Weak.IsValid())
				{
					bCommitting = false;
					Executions.erase(Handle.Id);
				}
				throw;
			}
			if (!Weak.IsValid()) return Restored > 0 ? Committed : Interrupted;
			bCommitting = false;
			if (Restored == 0)
			{
				Energy = Before;
				EraseEffect(CooldownEffect->Id);
				Finish(Handle.Id, true);
				return Ineffective;
			}
		}
		if (!PlayingWorld() || !Executions.contains(Handle.Id)) return Committed;
		auto* Controller = Execution.Controller.Get();
		if (!Controller || Controller->IsBeingDestroyed() || Controller->GetPawn() != GetOwner())
			Finish(Handle.Id, true);
		else if (auto Notify = OnCommitted)
		{
			try { Notify(Handle); }
			catch (...)
			{
				if (Weak.IsValid()) Executions.erase(Handle.Id);
				throw;
			}
		}
		return Committed;
	}

	auto DAbilitySystemComponent::Activate(FAbilityGrantHandle GrantHandle) -> EAbilityResult
	{
		auto Execution = Begin(GrantHandle);
		if (!Execution) return Execution.error();
		TWeakObjectPtr<DAbilitySystemComponent> Weak = this;
		auto Result = Commit(*Execution);
		if (Result == EAbilityResult::Committed && Weak.IsValid()) End(*Execution);
		return Result;
	}
}
