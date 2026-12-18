#pragma once

#include "CoreMinimal.h"
#include "NativeRHIEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "Modules/ModuleManager.h"
#include "RHIGlobals.h"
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

		auto TearDown() -> void override
		{
			RHI.reset();
			EXPECT_EQ(GDynamicRHI, nullptr);
			EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded("VulkanRHI"));
		}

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
}
