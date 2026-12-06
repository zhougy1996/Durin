#pragma once

#include "CoreMinimal.h"
#include "Actors/GameMode.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Components/PawnMovementComponent.h"
#include "Delegates/Delegate.h"
#include "DObject/WeakObjectPtr.h"
#include "RoadWeaverAPI.h"
#include "RoadWalk.gen.h"

namespace Durin { class DLevelStreaming; }

namespace Durin::RoadNet
{
	DCLASS()
	class DRoadWalkMovement : public DPawnMovementComponent
	{
		GENERATED_BODY()
	public:
		explicit DRoadWalkMovement(const FObjectInitializer& Initializer) : Super(Initializer) {}
	protected:
		auto PerformMovement(const FPawnControlIntent& Intent, float DeltaSeconds) -> void override;
	};

	DCLASS()
	class ARoadWalkPawn : public APawn
	{
		GENERATED_BODY()
	public:
		ROADWEAVER_API explicit ARoadWalkPawn(const FObjectInitializer& Initializer);
	};

	DCLASS()
	class ARoadWalkController : public APlayerController
	{
		GENERATED_BODY()
	public:
		ROADWEAVER_API explicit ARoadWalkController(const FObjectInitializer& Initializer);
	protected:
		auto BuildControlIntent(const FInputActionSnapshot& Input) const -> FPawnControlIntent override;
	};

	DCLASS()
	class ARoadWalkGameMode : public AGameMode
	{
		GENERATED_BODY()
	public:
		explicit ARoadWalkGameMode(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetPlayerControllerClass() const -> DClass* override;
		auto GetDefaultPawnClass() const -> DClass* override;
	protected:
		auto BeginPlay() -> void override;
		auto EndPlay(EEndPlayReason Reason) -> void override;
	private:
		struct FCellListener
		{
			TWeakObjectPtr<DLevelStreaming> Cell;
			FDelegateHandle Shown, Unloaded;
		};
		std::vector<FCellListener> CellListeners;
	};
}
