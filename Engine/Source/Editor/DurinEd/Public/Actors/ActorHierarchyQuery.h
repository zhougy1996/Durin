#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Misc/Guid.h"

namespace Durin
{
	class AActor;
	class DLevel;

	namespace ActorHierarchy
	{
		// Preserve same-level links to unpublished parents so projections can reconcile later additions.
		DURINED_API auto GetParent(const AActor& Actor) -> AActor*;
		DURINED_API auto GetEffectiveFolder(const DLevel& Level, const AActor& Actor) -> FGuid;
		DURINED_API auto HasFolder(const DLevel& Level, FGuid Id) -> bool;

		// Unique live selection in input order. Hidden parents still cover their descendants.
		DURINED_API auto SelectionRoots(std::span<AActor* const> Actors) -> std::vector<AActor*>;

		// Synchronous, topology must remain stable. False stops the whole traversal.
		DURINED_API auto VisitSubtrees(const DLevel& Level, std::span<AActor* const> Roots,
			const std::function<bool(AActor&)>& Visit) -> void;
	}
}
