#include "DefaultPlayerController.h"

#include "Input/InputCoreTypes.h"
#include "PlayerPawn.h"
#include "InteractionComponent.h"
#include "Misc/Paths.h"
#include "Logging/LogMacros.h"
#include "SandboxGameplayTuning.h"

namespace Durin::Sandbox
{
	namespace
	{
		auto SuppressMouseAxisCrosstalk(FVector2d Delta) -> FVector2d
		{
			const double AbsoluteX = std::abs(Delta.x);
			const double AbsoluteY = std::abs(Delta.y);
			if (AbsoluteX >= GameplayTuning::MouseDominantAxisThresholdCounts
				&& AbsoluteY <= GameplayTuning::MouseMinorAxisNoiseCounts)
			{
				Delta.y = 0.0;
			}
			else if (AbsoluteY >= GameplayTuning::MouseDominantAxisThresholdCounts
				&& AbsoluteX <= GameplayTuning::MouseMinorAxisNoiseCounts)
			{
				Delta.x = 0.0;
			}
			return Delta;
		}
	}

	ADefaultPlayerController::ADefaultPlayerController(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		auto& Actions = GetInputActions();
		require(Actions.DefineAction("Move", EInputActionType::Axis2D));
		require(Actions.DefineAction("Look", EInputActionType::Axis2D));
		require(Actions.DefineAction("Jump", EInputActionType::Button));
		require(Actions.DefineAction("Interact", EInputActionType::Button));
		require(Actions.DefineAction("Focus", EInputActionType::Button));
		require(Actions.DefineAction("Mend", EInputActionType::Button));
		FInputMappingContext Gameplay;
		Gameplay.Name = "Sandbox.Gameplay";
		Gameplay.Bindings = {
			{"MoveForward", "Move", FInputSource::Key(EKey::W), {0.0, 1.0}},
			{"MoveBackward", "Move", FInputSource::Key(EKey::S), {0.0, -1.0}},
			{"MoveLeft", "Move", FInputSource::Key(EKey::A), {-1.0, 0.0}},
			{"MoveRight", "Move", FInputSource::Key(EKey::D), {1.0, 0.0}},
			{"LookX", "Look", {EInputSourceKind::MouseX}, {1.0, 0.0}},
			{"LookY", "Look", {EInputSourceKind::MouseY}, {0.0, 1.0}},
			{"Jump", "Jump", FInputSource::Key(EKey::Space)},
			{"Interact", "Interact", FInputSource::Key(EKey::E)},
			{"Focus", "Focus", FInputSource::Key(EKey::Q)},
			{"Mend", "Mend", FInputSource::Key(EKey::R)}};
		require(Actions.AddContext(std::move(Gameplay)));
	}

	auto ADefaultPlayerController::OnPossessedPawnChanged(APawn* PreviousPawn, APawn* NewPawn) -> void
	{
		Super::OnPossessedPawnChanged(PreviousPawn, NewPawn);
		if (auto* Previous = Cast<APlayerPawn>(PreviousPawn)) Previous->GetAbilities()->CancelAll();
	}

	auto ADefaultPlayerController::OnControlIntentSubmitted(const FInputActionSnapshot& Input) -> void
	{
		auto Started = [&](std::string_view Name) {
			const auto& Action = Input.Get(Name);
			return Action.bStarted && !Action.bCancelled;
		};
		const bool Interact = Started("Interact"), Focus = Started("Focus"), Mend = Started("Mend");
		if (!Interact && !Focus && !Mend) return;
		TWeakObjectPtr<APlayerPawn> Player = Cast<APlayerPawn>(GetPawn());
		TWeakObjectPtr<ADefaultPlayerController> Controller = this;
		auto StillControlled = [&] {
			return Controller.IsValid() && Player.IsValid() && GetPawn() == Player.Get()
				&& Player.Get()->GetController() == this && !Player.Get()->GetHealthComponent()->IsDead();
		};
		if (Interact && StillControlled()) Player.Get()->GetInteractionUser()->Interact();
		if (Focus && StillControlled()) Player.Get()->GetAbilities()->Activate(Player.Get()->GetFocusGrant());
		if (Mend && StillControlled()) Player.Get()->GetAbilities()->Activate(Player.Get()->GetMendGrant());
	}

	auto ADefaultPlayerController::GetControlBindingsPath() -> std::filesystem::path
	{
		return std::filesystem::path(FPaths::LaunchSavedDir()) / "Configs" / "SandboxInput.bindings";
	}

	auto ADefaultPlayerController::BeginPlay() -> void
	{
		const auto Path = GetControlBindingsPath();
		std::error_code FileError;
		if (std::filesystem::exists(Path, FileError))
		{
			if (auto Result = LoadControlBindings(Path); !Result) DURIN_WARN("Sandbox input overrides: {}", Result.Message);
		}
		else if (FileError) DURIN_WARN("Sandbox input overrides: {}", FileError.message());
		Super::BeginPlay();
	}

	auto ADefaultPlayerController::LoadControlBindings(const std::filesystem::path& Path) -> FInputBindingResult
	{
		const FInputSource Keys[]{FInputSource::Key(EKey::F), FInputSource::Key(EKey::G), FInputSource::Key(EKey::H),
			FInputSource::Key(EKey::J), FInputSource::Key(EKey::K), FInputSource::Key(EKey::L),
			FInputSource::Key(EKey::Z), FInputSource::Key(EKey::X), FInputSource::Key(EKey::C), FInputSource::Key(EKey::V)};
		const FInputBindingFallback Fallbacks[]{{"Sandbox.Gameplay", "Focus", Keys}, {"Sandbox.Gameplay", "Mend", Keys}};
		auto Candidate = GetInputActions();
		if (auto Result = Candidate.LoadOverrides(Path, Fallbacks); !Result) return Result;
		for (const std::string_view Slot : {"MoveForward", "MoveBackward", "MoveLeft", "MoveRight",
			"LookX", "LookY", "Jump", "Interact", "Focus", "Mend"})
		{
			if (Candidate.GetBindingSource("Sandbox.Gameplay", Slot) == FInputSource::Key(EKey::Escape))
				return {EInputBindingError::ReservedSource, "Escape is reserved for releasing mouse capture.", "Sandbox.Gameplay", std::string(Slot)};
		}
		GetInputActions() = std::move(Candidate);
		return {};
	}

	auto ADefaultPlayerController::RebindControl(std::string_view Slot, FInputSource Source) -> FInputBindingResult
	{
		// Escape belongs to the host capture policy and never reaches action mapping.
		if (Source == FInputSource::Key(EKey::Escape))
			return {EInputBindingError::ReservedSource, "Escape is reserved for releasing mouse capture.", "Sandbox.Gameplay", std::string(Slot)};
		auto Candidate = GetInputActions();
		if (const auto Result = Candidate.Rebind("Sandbox.Gameplay", Slot, Source); !Result) return Result;
		if (const auto Result = Candidate.SaveOverrides(GetControlBindingsPath()); !Result) return Result;
		GetInputActions() = std::move(Candidate);
		CancelPlayerInput();
		return {};
	}

	auto ADefaultPlayerController::ResetControlBindings() -> FInputBindingResult
	{
		auto Candidate = GetInputActions();
		Candidate.ResetBindings();
		if (const auto Result = Candidate.SaveOverrides(GetControlBindingsPath()); !Result) return Result;
		GetInputActions() = std::move(Candidate);
		CancelPlayerInput();
		return {};
	}

	auto ADefaultPlayerController::BuildControlIntent(const FInputActionSnapshot& Input) const -> FPawnControlIntent
	{
		FPawnControlIntent Intent;
		Intent.Move = GameplayTuning::DigitalMoveScale * Input.Get("Move").Value;
		const auto& Jump = Input.Get("Jump");
		Intent.bJumpHeld = Jump.bActive;
		Intent.bJumpPressed = Jump.bStarted;
		Intent.bJumpReleased = Jump.bCompleted || Jump.bCancelled;
		const FVector2d MouseDelta = SuppressMouseAxisCrosstalk(Input.Get("Look").Value);
		Intent.Look = {
			MouseDelta.x * GameplayTuning::MouseIntentPerPixel,
			-MouseDelta.y * GameplayTuning::MouseIntentPerPixel};
		return Intent;
	}
}
