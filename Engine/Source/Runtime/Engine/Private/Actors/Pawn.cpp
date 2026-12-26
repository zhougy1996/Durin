#include "Actors/Pawn.h"

#include "Actors/Controller.h"
#include "Components/PawnMovementComponent.h"
#include "Components/SceneComponent.h"

namespace Durin
{
	APawn::APawn(const FObjectInitializer& ObjectInitializer)
		: APawn(ObjectInitializer, true)
	{
	}

	APawn::APawn(const FObjectInitializer& ObjectInitializer, bool bCreateDefaultRoot)
		: Super(ObjectInitializer)
	{
		if (bCreateDefaultRoot) SetRootComponent(CreateDefaultComponent<DSceneComponent>("Root"));
		SetActorTickEnabled(true);
	}

	auto APawn::AdmitControlIntent(const FPawnControlIntent& Intent) -> bool
	{
		if (!HasBegunPlay() || bHasPendingControlIntent
			|| !std::isfinite(Intent.Move.x)
			|| !std::isfinite(Intent.Move.y)
			|| !std::isfinite(Intent.Look.x)
			|| !std::isfinite(Intent.Look.y))
		{
			return false;
		}
		PendingControlIntent = Intent;
		PendingControlIntent.Move.x = std::clamp(PendingControlIntent.Move.x, -1.0, 1.0);
		PendingControlIntent.Move.y = std::clamp(PendingControlIntent.Move.y, -1.0, 1.0);
		PendingControlIntent.Look.x = std::clamp(PendingControlIntent.Look.x, -1.0, 1.0);
		PendingControlIntent.Look.y = std::clamp(PendingControlIntent.Look.y, -1.0, 1.0);
		bHasPendingControlIntent = true;
		return true;
	}

	auto APawn::ClearPendingControlIntent() -> void
	{
		PendingControlIntent = {};
		bHasPendingControlIntent = false;
	}

	auto APawn::Tick(float DeltaSeconds) -> void
	{
		if (bHasPendingControlIntent || ShouldMoveWithoutIntent())
		{
			const FPawnControlIntent Intent = PendingControlIntent;
			ClearPendingControlIntent();
			if (MovementComponent && !MovementComponent->IsBeingDestroyed() && MovementComponent->GetPawnOwner() == this)
			{
				MovementComponent->PerformMovement(Intent, DeltaSeconds);
			}
		}
		Super::Tick(DeltaSeconds);
	}

	auto APawn::SetMovementComponent(DPawnMovementComponent* Component) -> bool
	{
		if (!Component)
		{
			MovementComponent = nullptr;
			return true;
		}
		if (MovementComponent || Component->GetOwner() != this || Component->IsBeingDestroyed()) return false;
		MovementComponent = Component;
		return true;
	}

	auto APawn::DetachFromControllerPendingDestroy() -> void
	{
		if (auto* Current = GetController(); Current && Current->GetPawn() == this) Current->UnPossess();
	}

	auto APawn::EndPlay(EEndPlayReason Reason) -> void
	{
		if (Reason != EEndPlayReason::Destroyed) DetachFromControllerPendingDestroy();
		Super::EndPlay(Reason);
	}

	auto APawn::OnActorDestroyed() -> void
	{
		DetachFromControllerPendingDestroy();
		Super::OnActorDestroyed();
	}
}
