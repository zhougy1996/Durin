#include "InstanceCullingDispatchTestSupport.h"

TEST_F(FInstanceDispatchVulkanTests, MeasuresWrappedDispatch)
{
	const auto *File = std::getenv("DURIN_WRAPPED_DISPATCH_CSV");
	if (!File) GTEST_SKIP() << "Set DURIN_WRAPPED_DISPATCH_CSV";
	std::ofstream CSV(File);
	ASSERT_TRUE(CSV);
	CSV << "sample,single_dominant,mode,generated_bytes,cpu_ns,gpu_ns,dispatches,kernels_ns,native_max_x,profile,completion_ns,"
		   "uploads,upload_bytes,allocations,allocation_bytes,capacity,reuses,oversize,waits,inline_graphics_submit_infos\n";
	(void)Rendering->GetRenderer();
	RunWrappedDispatch(&CSV);
	EXPECT_TRUE(CSV.flush());
}
