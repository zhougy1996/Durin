#include "Actors/Controller.h"

#include "Actors/Pawn.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	AController::AController(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto AController::DetachPawn() -> void
	{
		if (!Pawn) return;
		Pawn->ClearPendingControlIntent();
		Pawn->Controller = nullptr;
		Pawn = nullptr;
	}

	auto AController::Possess(APawn* TargetPawn) -> void
	{
		auto* ControllerLevel = GetLevel();
		DWorld* World = ControllerLevel ? ControllerLevel->GetWorld() : nullptr;
		if (!World || !World->ContainsActor(this) || !World->ContainsActor(TargetPawn)
			|| IsBeingDestroyed() || TargetPawn->IsBeingDestroyed())
		{
			DURIN_WARN("Controller and pawn must be live actors in the same active World.");
			return;
		}
		if (World->IsShutdownRequested()) { DURIN_WARN("Possession is unavailable while the World is ending play."); return; }
		if (GetPawn() == TargetPawn) return;

		APawn* PreviousPawn = Pawn.Get();
		DetachPawn();
		if (auto* PreviousController = TargetPawn->GetController()) PreviousController->UnPossess();
		Pawn = TargetPawn;
		TargetPawn->Controller = this;
		OnPossessedPawnChanged(PreviousPawn, TargetPawn);
	}

	auto AController::UnPossess() -> void
	{
		APawn* PreviousPawn = Pawn.Get();
		if (!PreviousPawn) return;
		DetachPawn();
		OnPossessedPawnChanged(PreviousPawn, nullptr);
	}

	auto AController::SubmitControlIntent(const FPawnControlIntent& Intent) -> bool
	{
		return Pawn && Pawn->AdmitControlIntent(Intent);
	}

	auto AController::OnPossessedPawnChanged(APawn*, APawn*) -> void
	{
	}

	auto AController::EndPlay(EEndPlayReason Reason) -> void
	{
		UnPossess();
		Super::EndPlay(Reason);
	}

	auto AController::OnActorDestroyed() -> void
	{
		UnPossess();
		Super::OnActorDestroyed();
	}
}
