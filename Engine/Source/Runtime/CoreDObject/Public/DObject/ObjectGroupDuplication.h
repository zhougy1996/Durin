#pragma once

#include "CoreMinimal.h"
#include "DObject/Archive.h"
#include "DObject/Property.h"

namespace Durin
{
	// A PIE owner can supply detached reflected values without changing the live source.
	// References into separately streamed subtrees follow foreign World rules.
	struct FPIEDuplicationGraph
	{
		std::unordered_set<DObject*> StreamedRoots;
		std::unordered_map<const DObject*, FReflectedValueStorage> Replacements;
	};

	// Duplicate sibling roots in one identity map so references between their
	// subtrees resolve before validation and PostLoad on any member.
	COREDOBJECT_API auto DuplicateObjectGroup(std::span<DObject* const> Roots, DObject& Destination,
		std::unordered_map<DObject*, DObject*>& Copies, EDuplicateMode Mode = EDuplicateMode::Normal) -> std::expected<DObject*, FObjectGraphError>;

	// Stage a group under explicit, collision-free names. Transient sources are valid snapshots.
	COREDOBJECT_API auto DuplicateTransientObjectGroup(std::span<DObject* const> Roots, DObject& Destination,
		std::span<const FName> Names, std::unordered_map<DObject*, DObject*>& Copies) -> std::expected<DObject*, FObjectGraphError>;
}
