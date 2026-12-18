#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "StaticMesh/StaticMeshTestEnvironment.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAuthoredShaderEnvironment, FStaticMeshTestEnvironment> Environments;
}
