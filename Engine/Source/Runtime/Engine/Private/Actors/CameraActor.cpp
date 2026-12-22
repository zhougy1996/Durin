#include "Actors/CameraActor.h"

#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	ACameraActor::ACameraActor(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		CameraComponent = CreateDefaultComponent<DCameraComponent>("DCameraComponent");
		SetRootComponent(CameraComponent);
	}

	auto ACameraActor::FindAutoActivateCamera(const DWorld& World) -> ACameraActor*
	{
		const auto* Level = World.GetPersistentLevel();
		if (!Level) return nullptr;
		for (const auto& Actor : Level->GetActors())
			if (auto* Camera = Cast<ACameraActor>(Actor.Get()); Camera && Camera->bAutoActivateForPlayer
				&& !Camera->IsBeingDestroyed() && !Camera->IsPendingKill())
				return Camera;
		return nullptr;
	}

	auto ACameraActor::GetCameraComponent() const -> DCameraComponent*
	{
		return CameraComponent.Get();
	}
} // namespace Durin
