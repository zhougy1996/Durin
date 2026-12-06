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
		size_t LocalDirectDraws = 0;
		size_t IndirectDraws = 0;
		std::function<ERHIGPUReadbackState(FGPUCullingVisibilityCounts&)> PollVisibility;
	};
}
