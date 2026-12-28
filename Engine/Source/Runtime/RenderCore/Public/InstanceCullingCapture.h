#pragma once

#include "RHIGPUReadback.h"

namespace Durin
{
	struct FGPUCullingVisibilityCounts
	{
		uint32 Candidates = 0;
		uint32 Visible = 0;
		uint32 Culled = 0;
	};

	// Poll the argument readback belonging to this captured primary view.
	struct FInstanceCullingCapture
	{
		std::optional<size_t> LocalDirectDraws;
		std::optional<size_t> IndirectDraws;
		std::function<ERHIGPUReadbackState(FGPUCullingVisibilityCounts&)> PollVisibility;
	};
}
