#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"
#include "RHIResources.h"

namespace Durin
{
	// Validate all native identities and logical sources before committing.
	auto ApplyMetalTransitions(std::span<const FRHITransitionInfo> Transitions)
		-> std::optional<std::string>;
	auto GetMetalCanonicalBufferAccess(EBufferUsageFlags Usage) -> ERHIAccess;
}
