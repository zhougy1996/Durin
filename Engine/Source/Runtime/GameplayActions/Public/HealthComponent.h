#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "DObject/WeakObjectPtr.h"
#include "GameplayActionsAPI.h"
#include "GameplayTag.h"
#include "Math/Vector.h"
#include "HealthComponent.gen.h"

namespace Durin
{
	class AController;
	class DPrimitiveComponent;
	struct FHitResult;

	struct FPointDamage
	{
		GAMEPLAYACTIONS_API FPointDamage(const FHitResult& Hit, FVector3 InDirection);
		TWeakObjectPtr<DPrimitiveComponent> Primitive;
		TWeakObjectPtr<AActor> Actor;
		FVector3 ImpactPoint;
		FVector3 ImpactNormal;
		FVector3 Direction;
		bool bBlockingHit;
	};

	struct FDamageRequest
	{
		double Amount = 0;
		FGameplayTag Category;
		TWeakObjectPtr<AController> Instigator;
		TWeakObjectPtr<AActor> Causer;
		std::optional<FPointDamage> Point;
	};

	struct FHealthChange
	{
		double Requested;
		double Before;
		double After;
		std::optional<FDamageRequest> Damage;
		auto Delta() const -> double { return After - Before; }
	};

	DCLASS()
	class DHealthComponent final : public DActorComponent
	{
		GENERATED_BODY()
	public:
		GAMEPLAYACTIONS_API explicit DHealthComponent(const FObjectInitializer& Initializer);
		GAMEPLAYACTIONS_API auto Initialize(double Maximum, const FGameplayTagDictionary& Tags) -> bool;
		auto GetHealth() const -> double { return Health; }
		auto GetMaxHealth() const -> double { return MaxHealth; }
		auto IsDead() const -> bool { return Tags.has_value() && Health == 0; }

		GAMEPLAYACTIONS_API static auto ApplyDamage(AActor& Target, const FDamageRequest& Request) -> double;
		GAMEPLAYACTIONS_API static auto Heal(AActor& Target, double Amount) -> double;
		std::function<void(const FHealthChange&)> OnChanged;
		std::function<void(const FHealthChange&)> OnDeath;

	private:
		static auto Change(AActor& Target, double Amount, const FDamageRequest* Damage) -> double;
		std::optional<FGameplayTagDictionary> Tags;
		double Health = 0;
		double MaxHealth = 0;
		bool bDelivering = false;
	};
}
