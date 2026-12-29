#include "VulkanRHITestEnvironment.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHIGlobals.h"
#include "RHICommandList.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	auto RunVulkanTestFrame(const std::function<void()>& Body) -> void
	{
		ASSERT_EQ(GetActiveRHIBackend(), ERHIBackend::Vulkan);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			// A real frame boundary retires cached descriptors from the previous variant.
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.GetExecutor().SubmitBeginFrame();
			std::exception_ptr Failure;
			try { Body(); }
			catch (...) { Failure = std::current_exception(); }
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.GetExecutor().SubmitEndFrame();
			Commands.BlockUntilGPUIdle();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			if (Failure) std::rethrow_exception(Failure);
		});
	}
}
