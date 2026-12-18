#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetBuildEnvironment.h"

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FTaskEnvironment, FAssetForgeBuiltinsEnvironment> Environments;
}
