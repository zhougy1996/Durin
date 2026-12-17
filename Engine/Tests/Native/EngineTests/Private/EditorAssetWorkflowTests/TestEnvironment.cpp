#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAssetBuildEnvironment.h"

namespace Durin::Testing
{
	static TTestEnvironments<FAssetEnvironment, FAssetBuildModuleEnvironment> Environments;
}
