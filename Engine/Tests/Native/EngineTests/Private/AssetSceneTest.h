#pragma once

#include "RenderingTest.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/ObjectLifecycle.h"

namespace Durin::Testing
{
	class FAssetSceneTest : public FRenderingTest
	{
	protected:
		static void TearDownTestSuite()
		{
			// Preview worlds can load standalone assets that own device resources.
			FAssetCompilingManager::Get().FinishAllCompilation();
			CollectGarbage(EObjectFlags::NoFlags);
			FRenderingTest::TearDownTestSuite();
		}
	};
}
