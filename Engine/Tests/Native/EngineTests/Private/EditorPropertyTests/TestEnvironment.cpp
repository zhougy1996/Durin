#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"

namespace Durin::Testing
{
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment> Environments;
}
