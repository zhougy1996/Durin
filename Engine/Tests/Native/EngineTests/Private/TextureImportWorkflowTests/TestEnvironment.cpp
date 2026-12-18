#include "NativeAssetBuildEnvironment.h"
#include "NativeTaskEnvironment.h"

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FGameThreadTaskEnvironment> Environments;
}
