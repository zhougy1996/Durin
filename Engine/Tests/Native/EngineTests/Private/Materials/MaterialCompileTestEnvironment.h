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
	template<class Scheduler>
	using TMaterialCompileTestEnvironments = TTestEnvironments<FDerivedDataCacheEnvironment, Scheduler, FAssetEnvironment,
		FAuthoredShaderEnvironment, FRenderingThreadEnvironment, FAssetCompilingEnvironment>;
	using FMaterialCompileTestEnvironments = TMaterialCompileTestEnvironments<FTaskEnvironment>;
}
