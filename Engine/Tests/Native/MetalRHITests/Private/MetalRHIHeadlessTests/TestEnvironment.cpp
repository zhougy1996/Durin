#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment> Environments;
#else
	static TTestEnvironments<FTaskEnvironment> Environments;
#endif
}
