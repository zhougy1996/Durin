#pragma once

#include "CoreMinimal.h"
#include "RHIContext.h"

namespace Durin
{
	struct FMetalSubmissionState;
	auto CreateMetalCommandContext(std::shared_ptr<FMetalSubmissionState> State) -> std::unique_ptr<IRHICommandContext>;
}
