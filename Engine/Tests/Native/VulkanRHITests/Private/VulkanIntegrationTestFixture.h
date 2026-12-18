#pragma once

#include "CoreMinimal.h"
#include "NativeRHIEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "VulkanValidationTestConfig.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	class FVulkanIntegrationTest : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			ASSERT_TRUE(ValidationConfig.Set(DURIN_BUILD_DEBUG ? "on" : "off"));
		}

		auto TearDown() -> void override { RHI.reset(); }

		Testing::FScopedEnvironmentVariable DescriptorValidation{"DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION", "off"};
		FScopedVulkanValidationTestConfig ValidationConfig;
		std::optional<Testing::FScopedRHIEnvironment> RHI;
	};

	// Isolate cache contents, counters and validation state between cases.
	template<ERHIExecutionMode Mode, bool Validation = DURIN_BUILD_DEBUG>
	class TFreshVulkanRHITest : public FVulkanIntegrationTest
	{
	protected:
		auto SetUp() -> void override
		{
			ASSERT_TRUE(ValidationConfig.Set(Validation ? "on" : "off"));
			RHI.emplace(ERHIBackend::Vulkan, Mode);
		}
	};

	// Force validation even in non-debug builds. Each case starts with cold counters.
	using FVulkanValidationTests = TFreshVulkanRHITest<ERHIExecutionMode::Threaded, true>;
}
