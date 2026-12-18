#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "../MeshShaderEnvironment.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, Tests::FMeshShaderEnvironment> Environments;
}
