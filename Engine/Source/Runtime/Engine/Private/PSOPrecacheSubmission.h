#pragma once

#include "CoreMinimal.h"
#include "PSOPrecache.h"
#include "Tasks/Task.h"

namespace Durin
{
	// The manager owns every recorded acquisition, including on partial failure.
	auto SubmitMaterialPSOs(std::span<const FPSOPrecacheData> Initializers, EPSOPrecachePriority Priority,
		Tasks::FTaskEvent& Completion, std::vector<FPSOPrecacheRequestID>& RequiredIDs, std::vector<FPSOPrecacheRequestID>& Cached) -> void;
}
