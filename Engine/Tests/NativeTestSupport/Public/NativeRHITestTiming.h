#pragma once

#include "CoreMinimal.h"
#include "NativeTestTiming.h"
#include "RHIGlobals.h"

namespace Durin::Testing
{
	inline auto InitializeTestRHI(FRHIInitializationContext Context) -> bool
	{
		FScopedTestPhase Phase("RHIInit");
		return RHIInit(std::move(Context));
	}

	inline auto ExitTestRHI() -> void
	{
		FScopedTestPhase Phase("RHIExit");
		RHIExit();
	}
}
