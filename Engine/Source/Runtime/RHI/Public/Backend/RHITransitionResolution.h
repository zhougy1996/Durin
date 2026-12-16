#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"

namespace Durin::RHIPrivate
{
	// Ordered execution only. Explicit pairs never consult published state.
	RHI_API auto ResolveTransition(FRHITransitionInfo Info) -> FRHITransitionInfo;
	// RHI command storage borrows the original span when no resolution is needed.
	auto ResolveTransitions(std::span<const FRHITransitionInfo> Infos) -> std::vector<FRHITransitionInfo>;
}
