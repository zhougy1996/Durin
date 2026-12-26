#pragma once

#include "CoreMinimal.h"
#include "PSOPrecache.h"
#include "PipelineStateCache.h"

namespace Durin
{
	// The manager owns every recorded acquisition, including on partial failure.
	auto SubmitMaterialPSOs(std::span<const FPSOPrecacheData> Initializers, EPSOPrecachePriority Priority,
		std::vector<FPSOPrecacheRequestResult>& Active, std::vector<FPSOPrecacheRequestID>& Cached) -> void;
}
