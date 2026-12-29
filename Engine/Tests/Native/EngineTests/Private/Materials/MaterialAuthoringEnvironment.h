#pragma once

#include "NativeAssetEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironments.h"

namespace Durin::Testing
{
	using FMaterialAuthoringEnvironments = TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment>;
}
