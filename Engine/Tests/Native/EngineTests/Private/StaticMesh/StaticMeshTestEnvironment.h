#pragma once

#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "RenderingThreadTest.h"
#include "AssetForgeBuiltinsEnvironment.h"

namespace Durin::Testing
{
	using FStaticMeshAssetTestEnvironments = TAssetBuildTestEnvironments<FTaskEnvironment,
		FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment>;
	using FStaticMeshTestEnvironments = TAssetBuildTestEnvironments<FTaskEnvironment,
		FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment, FRenderingThreadEnvironment>;
}
