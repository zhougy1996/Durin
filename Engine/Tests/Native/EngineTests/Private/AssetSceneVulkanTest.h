#pragma once

#include "VulkanRenderingTest.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/ObjectLifecycle.h"

namespace Durin::Testing
{
	class FAssetSceneVulkanTest : public FVulkanRenderingTest
	{
	protected:
		static void TearDownTestSuite()
		{
			// Preview worlds can load standalone assets that own device resources.
			FAssetCompilingManager::Get().FinishAllCompilation();
			CollectGarbage(EObjectFlags::NoFlags);
			FVulkanRenderingTest::TearDownTestSuite();
		}
	};
}
