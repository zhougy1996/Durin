#include "PCH.VulkanRHI.h"
#include "VulkanSwapchain.h"

#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	namespace
	{
		auto MakeInput() -> FVulkanSwapchainSelectionInput
		{
			FVulkanSwapchainSelectionInput Input;
			Input.Capabilities.minImageCount = 2;
			Input.Capabilities.maxImageCount = 4;
			Input.Capabilities.currentExtent = vk::Extent2D{UINT32_MAX, UINT32_MAX};
			Input.Capabilities.minImageExtent = vk::Extent2D{64, 64};
			Input.Capabilities.maxImageExtent = vk::Extent2D{1920, 1080};
			Input.Capabilities.currentTransform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
			Input.Capabilities.supportedUsageFlags = RequiredSwapchainImageUsage;
			Input.Capabilities.supportedCompositeAlpha =
				vk::CompositeAlphaFlagBitsKHR::eOpaque;
			Input.Formats = {{vk::Format::eB8G8R8A8Unorm,
				vk::ColorSpaceKHR::eSrgbNonlinear},
				{vk::Format::eR8G8B8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear}};
			Input.PresentModes = {vk::PresentModeKHR::eImmediate,
				vk::PresentModeKHR::eFifo};
			Input.RequestedWidth = 2560;
			Input.RequestedHeight = 32;
			return Input;
		}
	}

	TEST(FVulkanSwapchainSelectionTests, RejectedPresentationCanStillOwnTheFence)
	{
		for (auto Result : {vk::Result::eSuccess, vk::Result::eSuboptimalKHR})
		{
			const auto Outcome = FVulkanPresentOutcome::FromResult(Result);
			EXPECT_TRUE(Outcome.bPresented);
			EXPECT_TRUE(Outcome.bQueueOperationsEnqueued);
		}
		for (auto Result : {vk::Result::eErrorOutOfDateKHR, vk::Result::eErrorSurfaceLostKHR})
		{
			const auto Outcome = FVulkanPresentOutcome::FromResult(Result);
			EXPECT_FALSE(Outcome.bPresented);
			EXPECT_TRUE(Outcome.bQueueOperationsEnqueued);
		}
		const auto Failure = FVulkanPresentOutcome::FromResult(vk::Result::eErrorOutOfHostMemory);
		EXPECT_FALSE(Failure.bPresented);
		EXPECT_FALSE(Failure.bQueueOperationsEnqueued);
	}

	TEST(FVulkanSwapchainSelectionTests, SelectsCompleteSupportedConfiguration)
	{
		auto Input = MakeInput();
		std::expected<FVulkanSwapchainConfiguration, std::string> Result;
		ASSERT_TRUE((Result = SelectVulkanSwapchainConfiguration(Input)))
			<< Result.error();
		EXPECT_EQ(Result->SurfaceFormat.format, vk::Format::eR8G8B8A8Srgb);
		EXPECT_EQ(Result->PresentMode, vk::PresentModeKHR::eFifo);
		EXPECT_EQ(Result->Extent, (vk::Extent2D{1920, 64}));
		EXPECT_EQ(Result->ImageCount, 2u);
		EXPECT_EQ(Result->ImageUsage, RequiredSwapchainImageUsage);
		EXPECT_EQ(Result->CompositeAlpha,
			vk::CompositeAlphaFlagBitsKHR::eOpaque);
	}

	TEST(FVulkanSwapchainSelectionTests, UnsynchronizedPrefersImmediateAndSupportedFallback)
	{
		auto Input = MakeInput();
		Input.PresentationPolicy = EViewportPresentationPolicy::Unsynchronized;
		Input.PresentModes = {vk::PresentModeKHR::eFifo, vk::PresentModeKHR::eMailbox, vk::PresentModeKHR::eImmediate};
		auto Result = SelectVulkanSwapchainConfiguration(Input);
		ASSERT_TRUE(Result) << Result.error();
		EXPECT_EQ(Result->PresentMode, vk::PresentModeKHR::eImmediate);
		EXPECT_EQ(Result->ImageCount, 2u);
		Input.PresentModes = {vk::PresentModeKHR::eFifo, vk::PresentModeKHR::eMailbox};
		Result = SelectVulkanSwapchainConfiguration(Input);
		ASSERT_TRUE(Result) << Result.error();
		EXPECT_EQ(Result->PresentMode, vk::PresentModeKHR::eMailbox);
		Input.PresentModes = {vk::PresentModeKHR::eFifo, vk::PresentModeKHR::eImmediate};
		Result = SelectVulkanSwapchainConfiguration(Input);
		ASSERT_TRUE(Result) << Result.error();
		EXPECT_EQ(Result->PresentMode, vk::PresentModeKHR::eImmediate);
		EXPECT_EQ(Result->ImageCount, 2u);
		Input.PresentModes = {vk::PresentModeKHR::eFifo};
		Result = SelectVulkanSwapchainConfiguration(Input);
		ASSERT_TRUE(Result) << Result.error();
		EXPECT_EQ(Result->PresentMode, vk::PresentModeKHR::eFifo);
		EXPECT_EQ(GetSwapchainAcquireTimeout(EViewportPresentationPolicy::Unsynchronized), UINT64_MAX);
	}

	TEST(FVulkanSwapchainSelectionTests, HonorsFixedExtentAndClampsImageCount)
	{
		auto Input = MakeInput();
		Input.Capabilities.currentExtent = vk::Extent2D{800, 600};
		Input.Capabilities.minImageCount = 3;
		Input.Capabilities.maxImageCount = 3;
		Input.PresentationPolicy = EViewportPresentationPolicy::BestEffort;
		Input.PresentModes = {vk::PresentModeKHR::eMailbox};
		std::expected<FVulkanSwapchainConfiguration, std::string> Result;
		ASSERT_TRUE((Result = SelectVulkanSwapchainConfiguration(Input)))
			<< Result.error();
		EXPECT_EQ(Result->Extent, (vk::Extent2D{800, 600}));
		EXPECT_EQ(Result->ImageCount, 3u);
		EXPECT_EQ(Result->PresentMode, vk::PresentModeKHR::eMailbox);
	}

	TEST(FVulkanSwapchainSelectionTests, BoundsOnlyBestEffortAcquisition)
	{
		EXPECT_EQ(GetSwapchainAcquireTimeout(
			EViewportPresentationPolicy::FramePaced), UINT64_MAX);
		EXPECT_EQ(GetSwapchainAcquireTimeout(
			EViewportPresentationPolicy::BestEffort),
			BestEffortAcquireTimeoutNanoseconds);
		EXPECT_GT(BestEffortAcquireTimeoutNanoseconds, 0u);
		EXPECT_LT(BestEffortAcquireTimeoutNanoseconds, UINT64_MAX);
	}

	TEST(FVulkanSwapchainSelectionTests, UsesDeterministicCompositeAlphaFallback)
	{
		const std::array Fallbacks{
			vk::CompositeAlphaFlagBitsKHR::ePreMultiplied,
			vk::CompositeAlphaFlagBitsKHR::ePostMultiplied,
			vk::CompositeAlphaFlagBitsKHR::eInherit};
		for (const auto Expected : Fallbacks)
		{
			auto Input = MakeInput();
			Input.Capabilities.supportedCompositeAlpha = Expected;
			std::expected<FVulkanSwapchainConfiguration, std::string> Result;
			ASSERT_TRUE((Result = SelectVulkanSwapchainConfiguration(Input)))
				<< Result.error();
			EXPECT_EQ(Result->CompositeAlpha, Expected);
		}
	}

	TEST(FVulkanSwapchainSelectionTests, UsesUndefinedFormatAndBestEffortFallbacks)
	{
		auto Input = MakeInput();
		Input.Formats = {{vk::Format::eUndefined,
			vk::ColorSpaceKHR::eSrgbNonlinear}};
		Input.PresentationPolicy = EViewportPresentationPolicy::BestEffort;
		Input.PresentModes = {vk::PresentModeKHR::eImmediate,
			vk::PresentModeKHR::eFifo};
		std::expected<FVulkanSwapchainConfiguration, std::string> Result;
		ASSERT_TRUE((Result = SelectVulkanSwapchainConfiguration(Input)))
			<< Result.error();
		EXPECT_EQ(Result->SurfaceFormat.format, vk::Format::eR8G8B8A8Srgb);
		EXPECT_EQ(Result->PresentMode, vk::PresentModeKHR::eImmediate);
	}

	TEST(FVulkanSwapchainSelectionTests, PrefersBgraSrgbOverLinearFallback)
	{
		auto Input = MakeInput();
		Input.Formats = {
			{vk::Format::eB8G8R8A8Unorm,
				vk::ColorSpaceKHR::eSrgbNonlinear},
			{vk::Format::eB8G8R8A8Srgb,
				vk::ColorSpaceKHR::eSrgbNonlinear}};
		std::expected<FVulkanSwapchainConfiguration, std::string> Result;
		ASSERT_TRUE((Result = SelectVulkanSwapchainConfiguration(Input))) << Result.error();
		EXPECT_EQ(Result->SurfaceFormat.format,
			vk::Format::eB8G8R8A8Srgb);
	}

	TEST(FVulkanSwapchainSelectionTests, OutOfDateAcquireKeepsSemaphoreAndDropsStaleImageUntilRecovery)
	{
		struct FDispatch
		{
			VkResult Result;
			auto getVkHeaderVersion() const -> uint32 { return VK_HEADER_VERSION; }
			auto vkAcquireNextImageKHR(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t* Image) const -> VkResult
			{
				*Image = Result == VK_SUCCESS ? 2 : 1;
				return Result;
			}
		};
		FSwapchainAcquireState State;
		auto Acquire = [&](VkResult Result) {
			return State.Acquire({}, {}, BestEffortAcquireTimeoutNanoseconds, {}, 2, FDispatch{Result});
		};
		ASSERT_EQ(Acquire(VK_SUCCESS), vk::Result::eSuccess);
		EXPECT_EQ(State.CurrentImageIndex, 2);
		for (auto Failure : {VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_OUT_OF_DATE_KHR, VK_NOT_READY, VK_TIMEOUT})
		{
			EXPECT_EQ(Acquire(Failure), static_cast<vk::Result>(Failure));
			EXPECT_EQ(State.CurrentImageIndex, -1);
			EXPECT_EQ(State.NextSemaphoreIndex, 1u);
		}
		ASSERT_EQ(Acquire(VK_SUBOPTIMAL_KHR), vk::Result::eSuboptimalKHR);
		EXPECT_EQ(State.CurrentImageIndex, 1);
		EXPECT_EQ(State.NextSemaphoreIndex, 0u);
		ASSERT_EQ(Acquire(VK_SUCCESS), vk::Result::eSuccess);
		EXPECT_EQ(State.CurrentImageIndex, 2);
		EXPECT_EQ(State.NextSemaphoreIndex, 1u);
	}

	TEST(FVulkanSwapchainSelectionTests, WaitsForDrawableExtentAfterMinimize)
	{
		auto Input = MakeInput();
		Input.Capabilities.currentExtent = vk::Extent2D{0, 0};
		EXPECT_FALSE(SelectVulkanSwapchainConfiguration(Input).has_value());
		Input.Capabilities.currentExtent = vk::Extent2D{1280, 720};
		const auto Restored = SelectVulkanSwapchainConfiguration(Input);
		ASSERT_TRUE(Restored.has_value());
		EXPECT_EQ(Restored->Extent, Input.Capabilities.currentExtent);
	}

	TEST(FVulkanSwapchainSelectionTests, RejectsIncompleteSurfaceSnapshots)
	{
		for (uint32 Case = 0; Case < 4; ++Case)
		{
			SCOPED_TRACE(Case);
			auto Input = MakeInput();
			if (Case == 0) Input.Formats.clear();
			if (Case == 1) Input.PresentModes.clear();
			if (Case == 2) Input.Capabilities.supportedUsageFlags =
				vk::ImageUsageFlagBits::eColorAttachment;
			if (Case == 3) Input.Capabilities.supportedCompositeAlpha = {};
			std::expected<FVulkanSwapchainConfiguration, std::string> Result;
			ASSERT_FALSE((Result = SelectVulkanSwapchainConfiguration(Input)));
			EXPECT_FALSE(Result.error().empty());
		}
	}

	TEST(FVulkanSwapchainSelectionTests, RejectsUnsupportedPolicyAndInvalidRanges)
	{
		for (uint32 Case = 0; Case < 3; ++Case)
		{
			SCOPED_TRACE(Case);
			auto Input = MakeInput();
			if (Case == 0) Input.PresentModes = {vk::PresentModeKHR::eImmediate};
			if (Case == 1)
			{
				Input.Capabilities.minImageCount = 3;
				Input.Capabilities.maxImageCount = 2;
			}
			if (Case == 2) Input.Capabilities.currentExtent = vk::Extent2D{0, 0};
			std::expected<FVulkanSwapchainConfiguration, std::string> Result;
			ASSERT_FALSE((Result = SelectVulkanSwapchainConfiguration(Input)));
			EXPECT_FALSE(Result.error().empty());
		}
	}
} // namespace Durin::VulkanRHI
