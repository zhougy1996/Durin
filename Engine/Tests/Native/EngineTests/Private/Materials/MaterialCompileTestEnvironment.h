#pragma once

#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "RenderingThreadTest.h"

namespace Durin::Testing
{
	using FMaterialCompileTestEnvironments = TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment,
		FAuthoredShaderEnvironment, FRenderingThreadEnvironment, FAssetCompilingEnvironment>;
}
