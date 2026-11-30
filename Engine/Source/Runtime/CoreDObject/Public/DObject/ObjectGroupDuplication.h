#pragma once

#include "DObject/Archive.h"

namespace Durin
{
	// Duplicate sibling roots in one identity map so references between their
	// subtrees resolve before validation and PostLoad on any member.
	COREDOBJECT_API auto DuplicateObjectGroup(std::span<DObject* const> Roots, DObject& Destination,
		std::unordered_map<DObject*, DObject*>& Copies, EDuplicateMode Mode = EDuplicateMode::Normal) -> std::expected<DObject*, FObjectGraphError>;
}
