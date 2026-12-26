#include "HealthComponent.h"

#include "ActionLifetime.h"
#include "Actors/Controller.h"
#include "Components/PrimitiveComponent.h"
#include "Math/Operations.h"

namespace Durin
{
	FPointDamage::FPointDamage(const FHitResult& Hit, FVector3 InDirection)
		: Primitive(Hit.Component), Actor(Hit.Actor), ImpactPoint(Hit.ImpactPoint),
		  ImpactNormal(Hit.ImpactNormal), Direction(InDirection), bBlockingHit(Hit.bBlockingHit)
	{
	}

	DHealthComponent::DHealthComponent(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		SetComponentTickEnabled(false);
	}

	auto DHealthComponent::Initialize(double Maximum, const FGameplayTagDictionary& Dictionary) -> bool
	{
		if (Tags || !std::isfinite(Maximum) || Maximum <= 0 || !Dictionary.Find("Damage").IsValid()) return false;
		Tags = Dictionary;
		Health = MaxHealth = Maximum;
		return true;
	}

	auto DHealthComponent::ApplyDamage(AActor& Target, const FDamageRequest& Request) -> double
	{
		return Change(Target, Request.Amount, &Request);
	}

	auto DHealthComponent::Heal(AActor& Target, double Amount) -> double
	{
		return Change(Target, Amount, nullptr);
	}

	auto DHealthComponent::Change(AActor& Target, double Amount, const FDamageRequest* Damage) -> double
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* World = Actions::LiveWorld(&Target);
		if (!World || !std::isfinite(Amount) || Amount <= 0) return 0;
		const auto Receivers = Target.FindComponentsByClass<DHealthComponent>();
		if (Receivers.size() != 1) return 0;
		auto* Receiver = Receivers.front();
		if (!Actions::Live(Receiver) || !Receiver->Tags || Receiver->IsDead() || Receiver->bDelivering) return 0;
		if (Damage)
		{
			const auto& Tags = *Receiver->Tags;
			const auto Category = Tags.Find(Damage->Category.GetText());
			if (!Category.GetParent().MatchesTag(Tags.Find("Damage"))) return 0;
			const auto ValidSource = [World](const auto& Weak) {
				return Weak.GetKey().IsNull() || Actions::LiveWorld(Weak.Get()) == World;
			};
			if (!ValidSource(Damage->Instigator) || !ValidSource(Damage->Causer)) return 0;
			if (Damage->Point)
			{
				const auto& Point = *Damage->Point;
				auto* Primitive = Point.Primitive.Get();
				if (!Point.bBlockingHit || Point.Actor.Get() != &Target || !Actions::Live(Primitive)
					|| Primitive->GetOwner() != &Target || !Math::IsFinite(Point.ImpactPoint)
					|| !Math::IsFinite(Point.ImpactNormal) || !Math::IsFinite(Point.Direction)
					|| Point.Direction == FVector3(0.0)) return 0;
			}
		}

		const double Before = Receiver->Health;
		const double After = Damage ? std::max(0.0, Before - Amount) : std::min(Receiver->MaxHealth, Before + Amount);
		if (Before == After) return 0;
		FHealthChange Event{Amount, Before, After, std::nullopt};
		if (Damage) Event.Damage = *Damage;
		TWeakObjectPtr<DHealthComponent> Weak = Receiver;
		Actions::TDeliveryGuard Guard(Receiver, &DHealthComponent::bDelivering);
		Receiver->Health = After;
		if (auto Notify = Receiver->OnChanged) Notify(Event);
		if (After == 0 && Actions::Live(Weak.Get()) && Actions::LiveWorld(Receiver->GetOwner()) == World)
		{
			if (auto Notify = Receiver->OnDeath) Notify(Event);
		}
		return std::abs(Event.Delta());
	}
}
