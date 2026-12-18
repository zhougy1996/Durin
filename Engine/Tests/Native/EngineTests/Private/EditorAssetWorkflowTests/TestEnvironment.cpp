#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAssetBuildEnvironment.h"

namespace Durin::Testing
{
	// The audit suite shuts down its own scheduler. Other suites share workers per suite.
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAssetBuildModuleEnvironment, FAssetForgeBuiltinsEnvironment> Environments;
}
