#pragma once

namespace Durin
{
	class DLevel;
	class AActor;

	// Retire an uncommitted spawn even if a gameplay callback throws.
	struct FActorSpawnGuard
	{
		FActorSpawnGuard(DLevel& InLevel, AActor* InActor) : Level(InLevel), Actor(InActor) {}
		FActorSpawnGuard(const FActorSpawnGuard&) = delete;
		FActorSpawnGuard& operator=(const FActorSpawnGuard&) = delete;
		~FActorSpawnGuard();
		void Release() { Actor = nullptr; }

	private:
		DLevel& Level;
		AActor* Actor;
	};
}
