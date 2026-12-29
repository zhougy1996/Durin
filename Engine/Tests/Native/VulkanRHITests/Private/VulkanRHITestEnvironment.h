#pragma once

#include "CoreMinimal.h"

#include "NativeRHIEnvironment.h"
#include "RHIInitialization.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	auto RunVulkanTestFrame(const std::function<void()>& Body) -> void;

	// Only for headless tests with fixed settings. RunVulkanTestFrame drains each case.
	template<ERHIExecutionMode Mode>
	class TVulkanRHITest : public testing::Test
	{
	protected:
		static void SetUpTestSuite() { Environment.emplace(Mode); }
		static void TearDownTestSuite() { Environment.reset(); }

	private:
		inline static std::optional<Testing::FScopedRHIEnvironment> Environment;
	};
}
