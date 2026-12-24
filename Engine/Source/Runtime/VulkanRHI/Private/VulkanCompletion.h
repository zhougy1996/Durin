#pragma once

#include "CoreMinimal.h"

#include "RHI.h"
#include "Threading/Runnable.h"
#include "VulkanPlatform.h"

namespace Durin { class FRunnableThread; }

namespace Durin::VulkanRHI
{
	class FVulkanDevice;

	// The native submission owner signals Wake when the set of queue heads changes.
	class FVulkanInterruptThread final : public FRunnable
	{
	public:
		explicit FVulkanInterruptThread(FVulkanDevice& InDevice);
		~FVulkanInterruptThread() override;
		bool Start();
		void Kick();
		static bool IsCurrent(const FVulkanDevice& Device);
	private:
		uint32 Run() override;
		void Fail(const vk::SystemError& Error);
		FVulkanDevice& Device;
		std::unique_ptr<FRunnableThread> Thread;
		vk::Semaphore Wake;
		std::atomic<uint64> WakeValue{0};
		std::atomic<bool> Stopping{false};
	};
} // namespace Durin::VulkanRHI
