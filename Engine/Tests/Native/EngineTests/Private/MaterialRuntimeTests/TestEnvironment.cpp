#include "NativeTestEnvironments.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

namespace Durin::Testing
{
	// Material publication is synchronous until a test explicitly starts compilation.
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment,
		FAssetBuildModuleEnvironment, FAuthoredShaderEnvironment> Environments;
}
