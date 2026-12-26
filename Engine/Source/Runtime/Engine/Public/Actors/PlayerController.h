#pragma once

#include "CoreMinimal.h"

#include "Actors/Controller.h"
#include "DObject/WeakObjectPtr.h"
#include "Input/InputActions.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"

#include "PlayerController.gen.h"

namespace Durin
{
	class FGameInputState;
	class APlayerState;
	class IGameLayer;

	// Translates raw local-player input and owns the local controller's transient camera target.
	DCLASS()
	class APlayerController : public AController, public IWorldPartitionStreamingSourceProvider
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit APlayerController(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto GetPlayerState() const -> APlayerState*;

		DPROPERTY(Edit)
		bool bEnableStreamingSource = true;
		DPROPERTY(Edit)
		bool bUseCameraAsStreamingSource = false;
		ENGINE_API virtual auto GetPlayerViewPoint() const -> FMinimalViewInfo;
		ENGINE_API virtual auto GetStreamingSourceLocationAndRotation(FVector3& Location, FQuat& Rotation) const -> void;
		virtual auto IsStreamingSourceEnabled() const -> bool { return bEnableStreamingSource; }
		ENGINE_API auto GetStreamingSource(FWorldPartitionStreamingSource& OutSource) const -> bool override;
		ENGINE_API auto SetViewTarget(AActor* Target) -> void;
		ENGINE_API auto GetViewTarget() const -> AActor*;
		auto GetInputActions() -> FInputActionEvaluator& { return InputActions; }
		auto GetInputActions() const -> const FInputActionEvaluator& { return InputActions; }
		// Host and World lifecycle boundaries cancel immediately, including while paused.
		ENGINE_API auto CancelPlayerInput() -> void;
		virtual auto CreateGameLayer() -> std::shared_ptr<IGameLayer> { return {}; }

	protected:
		// Derived controllers translate logical actions into source-neutral Pawn intent.
		ENGINE_API virtual auto BuildControlIntent(const FInputActionSnapshot& Input) const -> FPawnControlIntent;
		// Called once for a fresh sample accepted by the possessed Pawn.
		virtual auto OnControlIntentSubmitted(const FInputActionSnapshot&) -> void {}
		ENGINE_API auto OnPossessedPawnChanged(APawn* PreviousPawn, APawn* NewPawn) -> void override;
		ENGINE_API auto EndPlay(EEndPlayReason Reason) -> void override;
		ENGINE_API auto OnActorDestroyed() -> void override;

	private:
		TWeakObjectPtr<APlayerState> PlayerState;
		FInputActionEvaluator InputActions;
		auto PreparePlayerInput(const FGameInputState& Input) -> void;
		mutable TWeakObjectPtr<AActor> ViewTarget;

		friend class DWorld;
	};
}
