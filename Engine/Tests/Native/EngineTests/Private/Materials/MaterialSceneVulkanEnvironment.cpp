#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FGameThreadTaskEnvironment, FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment> Environments;
}
