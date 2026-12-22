#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"

#ifdef _WIN32
#include <vulkan/vulkan_core.h>
#endif

namespace Durin::Testing
{
#ifdef _WIN32
	// Keep the Windows driver initialized across cold RHI restarts. On NVIDIA
	// 582.66 a driver worker can fault when the last instance cycles repeatedly.
	// Use the loader directly to leave the RHI's Vulkan-Hpp dispatcher untouched.
	class FVulkanDriverEnvironment final : public ::testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			VkInstanceCreateInfo Info{};
			Info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
			// CPU-only selectors must still run without a usable Vulkan driver.
			// Hardware tests report initialization errors through their own RHI.
			VkInstance Candidate;
			if (vkCreateInstance(&Info, nullptr, &Candidate) != VK_SUCCESS) return;
			uint32 Count = 0;
			if (vkEnumeratePhysicalDevices(Candidate, &Count, nullptr) == VK_SUCCESS && Count)
				Instance = Candidate;
			else
				vkDestroyInstance(Candidate, nullptr);
		}

		auto TearDown() -> void override
		{
			if (Instance) vkDestroyInstance(Instance, nullptr);
			Instance = VK_NULL_HANDLE;
		}

	private:
		VkInstance Instance = VK_NULL_HANDLE;
	};

	static TTestEnvironments<FTaskEnvironment, FVulkanDriverEnvironment> Environments;
#else
	static TTestEnvironments<FTaskEnvironment> Environments;
#endif
}
