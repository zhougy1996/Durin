#pragma once

#include "CoreMinimal.h"
#include "DObject/Package.h"
#include <gtest/gtest.h>
#include "DObject/ObjectLifecycle.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInstance.h"
#include "StaticMeshRenderDataTestSupport.h"

namespace Durin::Tests::Preparation
{
#if DURIN_WITH_EDITOR
	inline auto MakeMaterial(Durin::EMaterialBlendMode BlendMode, bool bTwoSided = false, Durin::EMaterialDepthWritePolicy DepthWrite = Durin::EMaterialDepthWritePolicy::Automatic)
		-> Durin::FMaterialRenderProxy*
	{
		static Durin::FObjectKey RootHandle;
		auto* Root = Durin::Cast<Durin::DMaterial>(RootHandle.ResolveObjectPtr());
		if (!Durin::IsValid(Root))
		{
			Root = Durin::NewObject<Durin::DMaterial>();
			RootHandle = Durin::FObjectKey(Root);
		}
		// Earlier cases may have enabled asynchronous compilation. Capture only
		// accepted material programs, regardless of the case execution order.
		Root->CacheResourceShadersForRendering(Durin::EMaterialShaderPrecompileMode::Synchronous);
		auto* Material = Durin::NewObject<Durin::DMaterialInstanceConstant>();
		Durin::FMaterialPropertyOverrides Overrides;
		Overrides.bOverrideBlendMode = true;
		Overrides.bOverrideOpacityMaskThreshold = true;
		Overrides.bOverrideTwoSided = true;
		Overrides.bOverrideDepthWritePolicy = true;
		Overrides.Values.BlendMode = BlendMode;
		Overrides.Values.bTwoSided = bTwoSided;
		Overrides.Values.DepthWritePolicy = DepthWrite;
		Overrides.Values.OpacityMaskThreshold = 0.4f;
		EXPECT_TRUE(Material->SetParentAndPropertyOverrides(Root, Overrides));
		Material->CacheResourceShadersForRendering(Durin::EMaterialShaderPrecompileMode::Synchronous);
		return Material->GetRenderProxy();
	}
#endif
}
