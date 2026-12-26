#include "Actors/PlayerController.h"

#include "Actors/Pawn.h"
#include "Actors/PlayerState.h"
#include "Actors/CameraActor.h"
#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Input/GameInputState.h"

namespace Durin
{
	APlayerController::APlayerController(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto APlayerController::GetPlayerState() const -> APlayerState*
	{
		auto* State = PlayerState.Get();
		if (!State || State->IsBeingDestroyed() || !State->GetGameState()) return nullptr;
		auto* World = GetLevel()->GetWorld();
		return World && World->GetGameState() == State->GetGameState() ? State : nullptr;
	}

	auto APlayerController::GetPlayerViewPoint() const -> FMinimalViewInfo
	{
		return GetViewTarget()->CalcCamera();
	}

	auto APlayerController::GetStreamingSourceLocationAndRotation(FVector3& Location, FQuat& Rotation) const -> void
	{
		if (!bUseCameraAsStreamingSource)
			return GetViewTarget()->GetActorEyesViewPoint(Location, Rotation);
		const auto View = GetPlayerViewPoint();
		Location = View.Location;
		Rotation = View.Rotation;
	}

	auto APlayerController::GetStreamingSource(FWorldPartitionStreamingSource& OutSource) const -> bool
	{
		if (!IsStreamingSourceEnabled()) return false;
		OutSource = {GetFName()};
		FQuat Rotation;
		GetStreamingSourceLocationAndRotation(OutSource.Location, Rotation);
		return true;
	}

	auto APlayerController::GetViewTarget() const -> AActor*
	{
		auto* Level = GetLevel();
		auto* World = Level ? Level->GetWorld() : nullptr;
		auto IsActive = [World](AActor* Target) {
			return Target && !Target->IsBeingDestroyed() && World && World->ContainsActor(Target);
		};
		if (auto* Target = ViewTarget.Get(); IsActive(Target)) return Target;
		// Cache the fallback so showing the old level again does not steal the camera.
		AActor* Fallback = GetPawn();
		if (!IsActive(Fallback)) Fallback = const_cast<APlayerController*>(this);
		ViewTarget = Fallback;
		return Fallback;
	}

	auto APlayerController::SetViewTarget(AActor* Target) -> void
	{
		if (!Target) Target = this;
		if (IsPendingKill() || IsBeingDestroyed()) { DURIN_WARN("The player controller is being destroyed."); return; }
		if (Target->IsPendingKill() || Target->IsBeingDestroyed()) { DURIN_WARN("The requested view target is being destroyed."); return; }
		auto* ControllerLevel = GetLevel();
		DWorld* World = ControllerLevel ? ControllerLevel->GetWorld() : nullptr;
		if (!World || !World->ContainsActor(this) || !World->ContainsActor(Target))
		{
			DURIN_WARN("The view target must be a live actor in the controller's active World.");
			return;
		}
		if (World->IsShutdownRequested()) { DURIN_WARN("View targets cannot change while the World is ending play."); return; }
		ViewTarget = Target;
	}

	auto APlayerController::BuildControlIntent(const FInputActionSnapshot&) const -> FPawnControlIntent
	{
		return {};
	}

	auto APlayerController::OnPossessedPawnChanged(APawn* PreviousPawn, APawn* NewPawn) -> void
	{
		CancelPlayerInput();
		Super::OnPossessedPawnChanged(PreviousPawn, NewPawn);
		if (NewPawn)
		{
			ViewTarget = NewPawn;
			auto* Level = GetLevel();
			auto* World = Level ? Level->GetWorld() : nullptr;
			if (World && World->GetLocalPlayerController() == this)
				if (auto* Camera = ACameraActor::FindAutoActivateCamera(*World)) ViewTarget = Camera;
		}
		else if (ViewTarget.Get() == PreviousPawn) ViewTarget = this;
	}

	auto APlayerController::PreparePlayerInput(const FGameInputState& Input) -> void
	{
		InputActions.SetDeviceBlocked(Input.IsKeyboardBlocked(), Input.IsMouseBlocked());
		const auto& Sample = InputActions.Evaluate(Input);
		if (SubmitControlIntent(BuildControlIntent(Sample))) OnControlIntentSubmitted(Sample);
	}

	auto APlayerController::CancelPlayerInput() -> void
	{
		InputActions.Cancel();
		if (APawn* ControlledPawn = GetPawn()) ControlledPawn->ClearPendingControlIntent();
	}

	auto APlayerController::EndPlay(EEndPlayReason Reason) -> void
	{
		CancelPlayerInput();
		ViewTarget = nullptr;
		Super::EndPlay(Reason);
	}

	auto APlayerController::OnActorDestroyed() -> void
	{
		CancelPlayerInput();
		ViewTarget = nullptr;
		auto* State = PlayerState.Get();
		PlayerState.Reset();
		auto* World = GetLevel()->GetWorld();
		if (State && World && !World->IsShutdownRequested() && !State->IsBeingDestroyed())
			World->DestroyActor(State);
		Super::OnActorDestroyed();
	}
}
