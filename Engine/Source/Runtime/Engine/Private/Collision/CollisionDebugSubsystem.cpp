#include "Collision/CollisionDebugSubsystem.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"

namespace Durin
{
	DCollisionDebugSubsystem::DCollisionDebugSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}
	auto DCollisionDebugSubsystem::OnLevelDetached(DLevel& Level) noexcept -> void
	{
		if (LastHit && (!IsValid(LastHit->Actor) || LastHit->Actor->GetLevel() == &Level)) LastHit.reset();
	}
}
