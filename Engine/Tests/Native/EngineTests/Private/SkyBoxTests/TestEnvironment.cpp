#include "NativeTestEnvironments.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

namespace Durin::Testing
{
	static TTestEnvironments<FAssetBuildEnvironment, FAuthoredShaderEnvironment> Environments;
}
