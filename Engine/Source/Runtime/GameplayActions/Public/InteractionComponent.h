#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "DObject/WeakObjectPtr.h"
#include "GameplayActionsAPI.h"
#include "GameplayTagQuery.h"
#include "InteractionComponent.gen.h"

namespace Durin
{
	class AController;
	class APawn;
	class DPrimitiveComponent;
	class DInteractionComponent;

	enum class EInteractionResult : uint8 { NoTarget, Denied, AlreadyUsed, Interrupted, Applied };

	struct FInteractionCandidate
	{
		TWeakObjectPtr<APawn> User;
		TWeakObjectPtr<AController> Controller;
		TWeakObjectPtr<DPrimitiveComponent> Primitive;
		TWeakObjectPtr<DInteractionComponent> Endpoint;
	};

	DCLASS()
	class DInteractionUserComponent final : public DActorComponent
	{
		GENERATED_BODY()
	public:
		GAMEPLAYACTIONS_API explicit DInteractionUserComponent(const FObjectInitializer& Initializer);
		GAMEPLAYACTIONS_API auto Initialize(const FGameplayTagDictionary& Tags, double Range, double Height) -> bool;
		GAMEPLAYACTIONS_API auto Discover() const -> std::expected<FInteractionCandidate, EInteractionResult>;
		GAMEPLAYACTIONS_API auto Commit(const FInteractionCandidate& Candidate) -> EInteractionResult;
		GAMEPLAYACTIONS_API auto Interact() -> EInteractionResult;
		GAMEPLAYACTIONS_API auto GetFacts() const -> FGameplayTagContainer;
		auto IsInitialized() const -> bool { return Facts.has_value(); }
		auto Grant(const FGameplayTag& Tag) -> bool
		{
			return Facts && !Tag.MatchesTag(Facts->GetDictionary().Find("State.Dead")) && Facts->AddTag(Tag);
		}
		bool bEnabled = true;
		double PitchDegrees = 0;

	private:
		std::optional<FGameplayTagContainer> Facts;
		double Reach = 0;
		double EyeHeight = 0;
	};

	DCLASS()
	class DInteractionComponent final : public DActorComponent
	{
		GENERATED_BODY()
	public:
		GAMEPLAYACTIONS_API explicit DInteractionComponent(const FObjectInitializer& Initializer);
		bool bEnabled = true;
		bool bOneShot = true;
		// An explicitly cleared requirement allows any live user. An empty query denies.
		std::optional<FGameplayTagQuery> Requirement = FGameplayTagQuery{};
		std::function<bool(DInteractionUserComponent&)> Effect;
		std::function<void()> OnApplied;
		auto IsConsumed() const -> bool { return bConsumed; }

	private:
		friend class DInteractionUserComponent;
		bool bExecuting = false;
		bool bConsumed = false;
	};
}
