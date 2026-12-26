#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/TimerManager.h"
#include "GameplayAbilitiesAPI.h"
#include "GameplayTagQuery.h"
#include "GameplayAttributes.h"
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

	enum class EAttributeReason : uint8 { Instant, Cost, Applied, Removed, Expired, Periodic };

	struct FAttributeChange
	{
		FGameplayTag Attribute;
		FAttributeValue Before;
		FAttributeValue After;
		EAttributeReason Reason;
		std::optional<FAbilityEffectHandle> Effect;
		auto Delta() const -> double { return After.Current - Before.Current; }
	};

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
		// A timed tag, fixed heal or parameter-backed heal sampled at commit.
		std::variant<FTimedAbilityTag, double, FGameplayTag> Effect;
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
		GAMEPLAYABILITIES_API auto Initialize(const FGameplayTagDictionary& Dictionary, std::span<const FAttributeSpec> Schema,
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

		GAMEPLAYABILITIES_API auto GetEnergy() const -> double;
		GAMEPLAYABILITIES_API auto ReadAttribute(FGameplayTag Attribute) const -> std::optional<FAttributeValue>;
		GAMEPLAYABILITIES_API auto AdjustBase(FGameplayTag Attribute, double Delta) -> std::optional<FAttributeAdjustment>;
		GAMEPLAYABILITIES_API auto RegisterEffect(const FGameplayEffectDefinition& Definition) -> bool;
		GAMEPLAYABILITIES_API auto ApplyEffect(FGameplayTag Identity) -> std::optional<FAbilityEffectHandle>;
		GAMEPLAYABILITIES_API auto StackCount(FAbilityEffectHandle Handle) const -> uint32;
		GAMEPLAYABILITIES_API auto RemoveStack(FAbilityEffectHandle Handle) -> bool;
		std::function<void(const FAttributeChange&)> OnAttributeChanged;
		std::function<void(FAbilityEffectHandle, uint32, uint32)> OnStackChanged;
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
		friend struct FAbilityEffectTestAccess;
		struct FActiveEffect
		{
			FGameplayEffectDefinition Definition;
			uint32 Count = 1;
			uint64 Revision = 1;
			double Deadline = 0;
			FTimerHandle Expiry;
			FTimerHandle Pulse;

			auto Refresh(FTimerManager& Timers, FTimerHandle Replacement, double NewDeadline) -> bool
			{
				if (!Replacement.IsValid()) return false;
				Timers.ClearTimer(Expiry);
				Expiry = Replacement;
				Deadline = NewDeadline;
				++Revision;
				++Count;
				return true;
			}
		};
		auto Groups(double Now, uint64 Increment = 0) const -> std::vector<FModifierGroup>;
		auto StartEffect(const FGameplayEffectDefinition& Definition) -> std::optional<FAbilityEffectHandle>;
		auto Pulse(uint64 Id) -> void;
		auto Expire(uint64 Id, uint64 Revision) -> void;
		auto Publish(EAttributeReason Reason, std::optional<FAbilityEffectHandle> Handle = {},
			uint32 PreviousCount = 0, uint32 NewCount = 0) -> void;
		auto HealAmount(const FAbilityDefinition& Definition) const -> double;
		auto PlayingWorld() const -> DWorld*;
		auto Eligible(const FAbilityDefinition& Definition, AController* Controller) const -> EAbilityResult;
		auto ValidTag(const FTimedAbilityTag& Effect) const -> bool;
		auto Install(FTimedAbilityTag Effect) -> std::optional<FAbilityEffectHandle>;
		auto EraseEffect(uint64 Id) -> bool;
		auto Finish(uint64 Id, bool Cancelled) -> bool;

		std::optional<FGameplayTagDictionary> Tags;
		TWeakObjectPtr<DInteractionUserComponent> Facts;
		TWeakObjectPtr<DWorld> Session;
		FGameplayAttributes Attributes;
		FGameplayTag EnergyTag;
		std::vector<FAttributeValue> Published;
		std::vector<FGameplayEffectDefinition> Definitions;
		bool bCommitting = false;
		uint64 NextId = 1;
		std::map<uint64, FAbilityDefinition> Grants;
		std::map<uint64, FExecution> Executions;
		std::map<uint64, FActiveEffect> Effects;
	};
}
