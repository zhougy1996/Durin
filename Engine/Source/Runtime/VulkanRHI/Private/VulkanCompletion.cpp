#include "VulkanCompletion.h"
#include "VulkanSubmission.h"
#include "RHICommandList.h"
#include "VulkanDevice.h"
#include "VulkanQueue.h"
#include "VulkanMemory.h"
#include "Threading/RunnableThread.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		thread_local const FVulkanDevice* InterruptDevice = nullptr;
	}

	FVulkanInterruptThread::FVulkanInterruptThread(FVulkanDevice& InDevice) : Device(InDevice) {}

	bool FVulkanInterruptThread::Start()
	{
		vk::SemaphoreTypeCreateInfo Type(vk::SemaphoreType::eTimeline, 0);
		vk::SemaphoreCreateInfo Info;
		Info.setPNext(&Type);
		// A new tail cannot change the pending wait on a single physical queue.
		if (Device.GetPhysicalQueues().size() > 1) Wake = Device.GetHandle().createSemaphore(Info);
		Thread.reset(FRunnableThread::Create(this, "RHIInterruptThread"));
		return Thread != nullptr;
	}

	FVulkanInterruptThread::~FVulkanInterruptThread()
	{
		if (Thread)
		{
			Stopping.store(true);
			Kick();
			Thread->WaitForCompletion();
		}
		if (Wake) Device.GetHandle().destroySemaphore(Wake);
	}

	bool FVulkanInterruptThread::IsCurrent(const FVulkanDevice& Device)
	{
		return InterruptDevice == &Device;
	}

	void FVulkanInterruptThread::Kick()
	{
		check(IsInRHIExecutionThread() || FVulkanSubmissionCoordinator::IsSubmissionThread(Device));
		const auto Value = ++WakeValue;
		WakeValue.notify_one();
		if (!Wake) return;
		const vk::SemaphoreSignalInfo Info(Wake, Value);
		try
		{
			if (Device.GetGpuProperties().apiVersion >= VK_API_VERSION_1_2)
				Device.GetHandle().signalSemaphore(Info);
			else Device.GetHandle().signalSemaphoreKHR(Info);
		}
		catch (const vk::SystemError& Error)
		{
			Fail(Error);
		}
	}

	void FVulkanInterruptThread::Fail(const vk::SystemError& Error)
	{
		Stopping.store(true);
		const bool Lost = Error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost);
		for (auto* Queue : Device.GetPhysicalQueues()) Queue->FailSubmission(Lost);
	}

	uint32 FVulkanInterruptThread::Run()
	{
		InterruptDevice = &Device;
		const auto Queues = Device.GetPhysicalQueues();
		std::vector<vk::Semaphore> Semaphores(Queues.size() + 1);
		std::vector<uint64> Values(Queues.size() + 1);
		std::vector<vk::Fence> Fences;
		Fences.reserve(Queues.size());
		Semaphores[0] = Wake;
		try
		{
			for (;;)
			{
				// Snapshot before inspecting queue heads so a concurrent commit cannot be lost.
				Values[0] = WakeValue.load() + 1;
				if (Stopping.load()) break;
				uint32 Count = 1;
				Fences.clear();
				for (auto* Queue : Queues)
				{
					const auto Next = Queue->ProcessInterruptQueue();
					if (Next.Fence) Fences.push_back(Next.Fence->GetHandle());
					else if (Next.Token)
					{
						Semaphores[Count] = Queue->GetTimelineSemaphore();
						Values[Count++] = Next.Token;
					}
				}
				// Vulkan has no mixed fence/semaphore wait. Once a marker's
				// timeline has passed, wait for its callback instead of spinning.
				// Limit the delay for other queues and shutdown.
				constexpr uint64 Timeout = 10'000'000;
				if (!Fences.empty())
				{
					(void)Device.GetHandle().waitForFences(Fences, false, Wake ? 1'000'000 : Timeout);
					continue;
				}
				if (Count == 1)
				{
					WakeValue.wait(Values[0] - 1);
					continue;
				}
				const uint32 First = Wake ? 0 : 1;
				const vk::SemaphoreWaitInfo Info(vk::SemaphoreWaitFlagBits::eAny, Count - First,
					Semaphores.data() + First, Values.data() + First);
				// A bounded wait also permits shutdown if a lost device rejects the CPU signal.
				if (Device.GetGpuProperties().apiVersion >= VK_API_VERSION_1_2)
					(void)Device.GetHandle().waitSemaphores(Info, Timeout);
				else
					(void)Device.GetHandle().waitSemaphoresKHR(Info, Timeout);
			}
		}
		catch (const vk::SystemError& Error)
		{
			Fail(Error);
		}
		InterruptDevice = nullptr;
		return 0;
	}
} // namespace Durin::VulkanRHI
