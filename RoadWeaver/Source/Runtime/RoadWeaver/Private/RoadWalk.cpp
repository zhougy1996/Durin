#include "RoadWalk.h"

#include "Components/CameraComponent.h"
#include "Input/InputCoreTypes.h"
#include "Engine/World.h"
#include "Logging/LogMacros.h"

namespace Durin::RoadNet
{
	ARoadWalkController::ARoadWalkController(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		auto& Actions = GetInputActions();
		require(Actions.DefineAction("Move", EInputActionType::Axis2D));
		FInputMappingContext Walking;
		Walking.Name = "RoadWeaver.Walk";
		Walking.Bindings = {
			{"Forward", "Move", FInputSource::Key(EKey::W), {1., 0.}},
			{"Back", "Move", FInputSource::Key(EKey::S), {-1., 0.}},
			{"Left", "Move", FInputSource::Key(EKey::A), {0., -1.}},
			{"Right", "Move", FInputSource::Key(EKey::D), {0., 1.}}};
		require(Actions.AddContext(std::move(Walking)));
	}

	auto ARoadWalkController::BuildControlIntent(const FInputActionSnapshot& Input) const -> FPawnControlIntent
	{
		return {.Move = Input.Get("Move").Value};
	}

	ARoadWalkPawn::ARoadWalkPawn(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		verify(SetMovementComponent(CreateDefaultComponent<DRoadWalkMovement>("WalkMovement")));
		auto* Camera = CreateDefaultComponent<DCameraComponent>("WalkCamera");
		verify(Camera->SetupAttachment(GetRootComponent()));
		Camera->SetLookAt({-8., 0., 14.}, {3., 0., 0.});
	}

	auto DRoadWalkMovement::PerformMovement(const FPawnControlIntent& Intent, float DeltaSeconds) -> void
	{
		constexpr double SpeedMetersPerSecond = 12.;
		const FVector3 Direction(Intent.Move, 0.);
		SetVelocity(SpeedMetersPerSecond * Direction / std::max(1., glm::length(Direction)));
		if (GetVelocity() != FVector3(0.))
		{
			auto* Pawn = GetPawnOwner();
			Pawn->SetActorLocation(Pawn->GetActorTransform().Translation + GetVelocity() * double(DeltaSeconds));
		}
	}

	auto ARoadWalkGameMode::GetPlayerControllerClass() const -> DClass* { return ARoadWalkController::StaticClass(); }
	auto ARoadWalkGameMode::GetDefaultPawnClass() const -> DClass* { return ARoadWalkPawn::StaticClass(); }

	auto ARoadWalkGameMode::BeginPlay() -> void
	{
		Super::BeginPlay();
		auto* World = GetLevel()->GetWorld();
		if (!World || World->GetWorldType() != EWorldType::PIE) return;
		for (const auto& Entry : World->GetStreamingLevels())
		{
			auto* Cell = Cast<DWorldPartitionCell>(Entry.Get());
			if (!Cell) continue;
			const FName Name = Cell->GetFName();
			CellListeners.push_back({Cell,
				Cell->OnLevelShown.AddLambda([Name] { DURIN_INFO("Road walk: {} visible", Name.ToString()); }),
				Cell->OnLevelUnloaded.AddLambda([Name] { DURIN_INFO("Road walk: {} unloaded", Name.ToString()); })});
		}
	}

	auto ARoadWalkGameMode::EndPlay(EEndPlayReason Reason) -> void
	{
		for (const auto& Listener : CellListeners)
			if (auto* Cell = Listener.Cell.Get())
			{
				Cell->OnLevelShown.Remove(Listener.Shown);
				Cell->OnLevelUnloaded.Remove(Listener.Unloaded);
			}
		CellListeners.clear();
		Super::EndPlay(Reason);
	}
}
