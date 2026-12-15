#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "DObject/DObjectArray.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Components/ActorComponent.h"

namespace Durin
{
	// Keys survive callbacks and GC between slices without retaining removed objects.
	struct FLevelActivation
	{
		enum class EStep : uint8 { Register, BeginPlay, Remove };
		EStep Step;
		std::vector<FObjectKey> Actors;
		std::vector<FObjectKey> Components;
		FObjectKey CurrentActor;

		FLevelActivation(const DLevel& Level, EStep InStep) : Step(InStep)
		{
			Actors.reserve(Level.GetActors().size());
			for (const auto& Actor : Level.GetActors()) Actors.emplace_back(Actor.Get());
			if (Step != EStep::Remove) std::ranges::reverse(Actors);
		}

		auto CaptureComponents(const AActor& Actor) -> void
		{
			Components.reserve(Actor.GetComponents().size());
			for (const auto& Component : Actor.GetComponents()) Components.emplace_back(Component.Get());
			std::ranges::reverse(Components);
		}

		auto HasWork() const -> bool { return !Actors.empty() || !Components.empty(); }

		// Teardown must unregister pending-kill objects that still have a matching serial.
		auto Resolve(FObjectKey Key) const -> DObject*
		{
			return Step == EStep::Remove ? GDObjectArray.Resolve(Key) : ResolveObjectKey(Key);
		}

		// Charge one slot even if a previous callback removed the object.
		template<class ActorFn, class ComponentFn>
		auto Advance(DLevel& Level, ActorFn&& VisitActor, ComponentFn&& VisitComponent) -> void
		{
			const bool bComponent = !Components.empty();
			auto& Keys = bComponent ? Components : Actors;
			const auto Key = Keys.back();
			Keys.pop_back();
			if (!bComponent) CurrentActor = Key;
			auto* Actor = Cast<AActor>(Resolve(CurrentActor));
			if (!Actor || !Level.ContainsActor(Actor)) return;
			if (!bComponent) VisitActor(*Actor);
			else if (auto* Component = Cast<DActorComponent>(Resolve(Key));
				Component && Component->GetOwner() == Actor && Component->IsOwnedByActor())
				VisitComponent(*Actor, *Component);
		}
	};
}
