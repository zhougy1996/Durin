#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "RenderingThreadTest.h"

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FTaskEnvironment, FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment, FRenderingThreadEnvironment> Environments;
}
