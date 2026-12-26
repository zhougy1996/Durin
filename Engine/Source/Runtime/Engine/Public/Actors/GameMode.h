#pragma once

#include "CoreMinimal.h"

#include "Engine/Actor.h"

#include "GameMode.gen.h"

namespace Durin
{
	class APlayerStart;
	class APlayerController;
	class AController;
	class DWorld;

	// Owns local player creation and spawn rules for both first play and restart.
	DCLASS()
	class AGameMode : public AActor
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit AGameMode(const FObjectInitializer& ObjectInitializer);
		ENGINE_API virtual auto GetGameStateClass() const -> DClass*;
		ENGINE_API virtual auto GetPlayerStateClass() const -> DClass*;
		ENGINE_API virtual auto GetPlayerControllerClass() const -> DClass*;
		ENGINE_API virtual auto GetDefaultPawnClass() const -> DClass*;
		ENGINE_API virtual auto ChoosePlayerStart(AController* Player) const -> APlayerStart*;

		// Preserve an existing pawn. On success the controller owns the possession pair.
		ENGINE_API virtual auto RestartPlayer(AController* NewPlayer) -> std::expected<void, std::string>;

	protected:
		// Called with the World state published, before Login.
		ENGINE_API virtual auto InitGameState() -> void;

		// The default starts Actors now. Overrides may call Super::StartPlay() later.
		ENGINE_API virtual auto StartPlay() -> void;

		// The World binds the returned controller before asking how the player should start.
		ENGINE_API virtual auto Login() -> std::expected<APlayerController*, std::string>;
		ENGINE_API virtual auto HandleStartingNewPlayer(APlayerController* NewPlayer) -> std::expected<void, std::string>;

	private:
		friend class DWorld;
		bool bRestartingPlayer = false;
	};
}
