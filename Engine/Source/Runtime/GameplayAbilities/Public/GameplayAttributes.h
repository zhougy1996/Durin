#pragma once

#include "CoreMinimal.h"
#include "GameplayAbilitiesAPI.h"
#include "GameplayTag.h"

namespace Durin
{
	enum class EAttributeKind : uint8 { Resource, Parameter };
	enum class EAttributeOp : uint8 { Add, Multiply };

	struct FAttributeSpec
	{
		FGameplayTag Attribute;
		EAttributeKind Kind;
		double Base;
		double Min;
		double Max;
	};

	struct FAttributeModifier
	{
		FGameplayTag Attribute;
		EAttributeOp Op;
		double Magnitude;
	};

	struct FAttributeAdjustment
	{
		double Requested;
		double Actual;
	};

	struct FAttributeValue
	{
		double Base;
		double Current;
		auto operator==(const FAttributeValue&) const -> bool = default;
	};

	struct FModifierGroup
	{
		std::span<const FAttributeModifier> Modifiers;
		uint32 Count;
	};

	// Pure value operations. Active contributions are borrowed only for evaluation.
	class FGameplayAttributes
	{
	public:
		GAMEPLAYABILITIES_API auto Initialize(const FGameplayTagDictionary& Tags, std::span<const FAttributeSpec> Schema) -> bool;
		GAMEPLAYABILITIES_API auto Find(FGameplayTag Attribute) const -> const FAttributeSpec*;
		GAMEPLAYABILITIES_API auto Evaluate(FGameplayTag Attribute, std::span<const FModifierGroup> Groups = {}) const
			-> std::optional<FAttributeValue>;
		GAMEPLAYABILITIES_API auto Adjust(FGameplayTag Attribute, double Delta, std::span<const FModifierGroup> Groups = {})
			-> std::optional<double>;
		GAMEPLAYABILITIES_API auto CanSpend(FGameplayTag Attribute, double Cost) const -> bool;
		auto Entries() const -> const std::vector<FAttributeSpec>& { return Values; }

	private:
		friend class DAbilitySystemComponent;
		auto RestoreResource(FGameplayTag Attribute, double Before) -> void;
		std::vector<FAttributeSpec> Values;
	};

	struct FPeriodicResource
	{
		FGameplayTag Attribute;
		double Delta;
		double Period;
	};

	struct FGameplayEffectDefinition
	{
		FGameplayTag Identity;
		double Duration = 0;
		// Zero creates independent instances. A positive cap aggregates by target.
		uint32 StackLimit = 0;
		std::vector<FGameplayTag> GrantedTags;
		std::vector<FAttributeModifier> Modifiers;
		std::optional<FPeriodicResource> Pulse;
	};
}
