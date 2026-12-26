#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin::Actions
{
	// A callback can retire its own component and collect garbage before returning.
	template<class T>
	class TDeliveryGuard
	{
	public:
		TDeliveryGuard(T* Owner, bool T::*Flag) : Weak(Owner), Member(Flag) { Owner->*Member = true; }
		~TDeliveryGuard() { if (auto* Owner = Weak.Get()) Owner->*Member = false; }
		TDeliveryGuard(const TDeliveryGuard&) = delete;
		auto operator=(const TDeliveryGuard&) -> TDeliveryGuard& = delete;

	private:
		TWeakObjectPtr<T> Weak;
		bool T::*Member;
	};

	inline auto LiveWorld(AActor* Actor) -> DWorld*
	{
		if (!IsValid(Actor) || Actor->IsBeingDestroyed() || !Actor->HasBegunPlay() || Actor->IsEndingPlay()) return nullptr;
		auto* Level = Actor->GetLevel();
		auto* World = Level ? Level->GetWorld() : nullptr;
		return IsValid(World) && !World->IsShutdownRequested() && World->HasBegunPlay() ? World : nullptr;
	}

	inline auto Live(const DActorComponent* Component) -> bool
	{
		return IsValid(Component) && Component->IsRegistered() && Component->HasBegunPlay()
			&& !Component->IsEndingPlay() && !Component->IsBeingDestroyed();
	}
}
