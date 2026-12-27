#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"

namespace Durin
{
	auto GetMetalCanonicalBufferAccess(EBufferUsageFlags Usage) -> ERHIAccess;
}
