#include "InstanceCullingDispatchTestSupport.h"

TEST_F(FInstanceDispatchVulkanTests, WrappedDispatchAcrossViews)
{
	(void)Rendering->GetRenderer();
	RunWrappedDispatch(nullptr);
}
