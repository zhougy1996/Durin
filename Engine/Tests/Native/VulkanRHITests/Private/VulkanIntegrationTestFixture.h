#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "Modules/ModuleManager.h"
#include "RHIGlobals.h"
#include "VulkanValidationTestConfig.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	inline auto ExpectVulkanModuleUnloaded() -> void
	{
		if (FModuleManager::Get().IsModuleLoaded("VulkanRHI"))
			EXPECT_TRUE(FModuleManager::Get().UnloadModule("VulkanRHI"));
	}

	class FVulkanIntegrationTest : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			if (const char* Existing = std::getenv("DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION"))
				PreviousDescriptorValidationMode = Existing;
			_putenv_s("DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION", "off");
			ASSERT_TRUE(ValidationConfig.Set(DURIN_BUILD_DEBUG ? "on" : "off"));
		}

		auto TearDown() -> void override
		{
			EXPECT_EQ(GDynamicRHI, nullptr);
			ExpectVulkanModuleUnloaded();
			_putenv_s("DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION",
				PreviousDescriptorValidationMode ? PreviousDescriptorValidationMode->c_str() : "");
		}

		std::optional<std::string> PreviousDescriptorValidationMode;
		FScopedVulkanValidationTestConfig ValidationConfig;
	};
}
