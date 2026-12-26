#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/TimerManager.h"
#include "GameplayAbilitiesAPI.h"
#include "GameplayTagQuery.h"
#include "AbilitySystemComponent.gen.h"

namespace Durin
{
	class AController;
	class DInteractionUserComponent;
	class DWorld;
	class DAbilitySystemComponent;

	template<class Kind>
	class TAbilityHandle
	{
	public:
		TAbilityHandle() = default;
		auto operator==(const TAbilityHandle&) const -> bool = default;

	private:
		friend class DAbilitySystemComponent;
		TAbilityHandle(FObjectKey InOwner, uint64 InId) : Owner(InOwner), Id(InId) {}
		FObjectKey Owner;
		uint64 Id = 0;
	};

	using FAbilityGrantHandle = TAbilityHandle<struct FGrantKind>;
	using FAbilityExecutionHandle = TAbilityHandle<struct FExecutionKind>;
	using FAbilityEffectHandle = TAbilityHandle<struct FEffectKind>;

	struct FTimedAbilityTag
	{
		FGameplayTag Tag;
		double Seconds = 0;
	};

	struct FAbilityDefinition
	{
		FGameplayTag Ability;
		double Cost = 0;
		FTimedAbilityTag Cooldown;
		// Either a finite tag contribution or an instant positive heal.
		std::variant<FTimedAbilityTag, double> Effect;
		std::optional<FGameplayTagQuery> Requirement;
	};

	enum class EAbilityResult : uint8
	{
		InvalidGrant, Interrupted, Dead, Blocked, Busy, Cooldown, InsufficientEnergy, Ineffective, Ready, Committed
	};

	DCLASS()
	class DAbilitySystemComponent final : public DActorComponent
	{
		GENERATED_BODY()
	public:
		GAMEPLAYABILITIES_API explicit DAbilitySystemComponent(const FObjectInitializer& Initializer);
		GAMEPLAYABILITIES_API auto Initialize(const FGameplayTagDictionary& Dictionary, double Maximum,
			DInteractionUserComponent* BaseFacts = nullptr) -> bool;
		GAMEPLAYABILITIES_API auto Grant(const FAbilityDefinition& Definition) -> std::optional<FAbilityGrantHandle>;
		GAMEPLAYABILITIES_API auto Revoke(FAbilityGrantHandle Grant) -> bool;
		GAMEPLAYABILITIES_API auto Check(FAbilityGrantHandle Grant) const -> EAbilityResult;
		GAMEPLAYABILITIES_API auto Begin(FAbilityGrantHandle Grant) -> std::expected<FAbilityExecutionHandle, EAbilityResult>;
		GAMEPLAYABILITIES_API auto Commit(FAbilityExecutionHandle Execution) -> EAbilityResult;
		GAMEPLAYABILITIES_API auto End(FAbilityExecutionHandle Execution, bool Cancelled = false) -> bool;
		GAMEPLAYABILITIES_API auto Activate(FAbilityGrantHandle Grant) -> EAbilityResult;
		GAMEPLAYABILITIES_API auto CancelAll() -> void;
		GAMEPLAYABILITIES_API auto Shutdown() -> void;
		GAMEPLAYABILITIES_API auto EndPlay(EEndPlayReason Reason) -> void override;

		auto GetEnergy() const -> double { return Energy; }
		GAMEPLAYABILITIES_API auto GetFacts() const -> FGameplayTagContainer;
		GAMEPLAYABILITIES_API auto ApplyTimedTag(FTimedAbilityTag Effect) -> std::optional<FAbilityEffectHandle>;
		GAMEPLAYABILITIES_API auto RemoveEffect(FAbilityEffectHandle Handle) -> bool;
		GAMEPLAYABILITIES_API auto Remaining(FAbilityEffectHandle Handle) const -> double;
		std::function<void(FAbilityExecutionHandle)> OnCommitted;
		std::function<void(FAbilityExecutionHandle, bool)> OnEnded;

	private:
		struct FExecution
		{
			uint64 Grant;
			TWeakObjectPtr<AController> Controller;
			bool Committed = false;
		};
		struct FActiveTag
		{
			FGameplayTag Tag;
			double Deadline;
			FTimerHandle Timer;
		};
		auto PlayingWorld() const -> DWorld*;
		auto Eligible(const FAbilityDefinition& Definition, AController* Controller) const -> EAbilityResult;
		auto ValidTag(const FTimedAbilityTag& Effect) const -> bool;
		auto Install(FTimedAbilityTag Effect) -> std::optional<FAbilityEffectHandle>;
		auto EraseEffect(uint64 Id) -> bool;
		auto Finish(uint64 Id, bool Cancelled) -> bool;

		std::optional<FGameplayTagDictionary> Tags;
		TWeakObjectPtr<DInteractionUserComponent> Facts;
		TWeakObjectPtr<DWorld> Session;
		double Energy = 0;
		bool bCommitting = false;
		uint64 NextId = 1;
		std::map<uint64, FAbilityDefinition> Grants;
		std::map<uint64, FExecution> Executions;
		std::map<uint64, FActiveTag> Effects;
	};
}
