#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

namespace Durin::Testing
{
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment, FAssetBuildModuleEnvironment, FAuthoredShaderEnvironment> Environments;
}
