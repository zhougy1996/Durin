#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "../MeshShaderEnvironment.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FGameThreadTaskEnvironment, Tests::FMeshShaderEnvironment> Environments;
}
