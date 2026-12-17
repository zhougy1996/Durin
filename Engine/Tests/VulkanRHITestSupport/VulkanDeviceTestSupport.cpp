#include "VulkanDeviceTestSupport.h"

#include "RHICommandList.h"
#include "VulkanRHIPrivate.h"
#include "VulkanContext.h"
#include "VulkanDevice.h"
#include "VulkanDynamicRHI.h"
#include "VulkanQueue.h"

namespace Durin::VulkanRHI
{
	auto GetVulkanTestDispatcher() -> FTestDispatcher
	{
		auto& RHI = *static_cast<IVulkanDynamicRHI*>(GDynamicRHI);
		FTestDispatcher Dispatcher;
		Dispatcher.init(::vkGetInstanceProcAddr);
		Dispatcher.init(RHI.RHIGetVkInstance());
		Dispatcher.init(RHI.RHIGetVkDevice());
		return Dispatcher;
	}

	auto GetVulkanDeviceForTest(FVulkanDynamicRHI& RHI) -> FVulkanDevice*
	{
		FVulkanDevice* Device = nullptr;
		auto ReadDevice = [&] {
			auto* Context = static_cast<FVulkanCommandListContext*>(
				static_cast<FDynamicRHI&>(RHI).RHIGetDefaultContext());
			Device = Context ? &Context->GetQueue()->GetDevice() : nullptr;
		};
		if (GRHIThread && !IsInRHIThread())
			GCommandListExecutor.ExecuteSynchronousOperation(false, ReadDevice);
		else ReadDevice();
		return Device;
	}

	auto GetVulkanDeviceDescriptionForTiming() -> std::string
	{
		const auto& Props = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetGpuProperties();
		FRHIDiagnosticAvailability Availability;
		auto CaptureAvailability = [&] { Availability = GDynamicRHI->RHIGetDiagnosticSnapshot().Availability; };
		if (GRHIThread && !IsInRHIThread())
			GCommandListExecutor.ExecuteSynchronousOperation(false, CaptureAvailability);
		else CaptureAvailability();
		return std::format("gpu={}\nvendor={}\ndevice={}\ndriver={}\napi={}\nvalidation_active={}\ndebug_utils_active={}\n",
			Props.deviceName.data(), Props.vendorID, Props.deviceID, Props.driverVersion, Props.apiVersion,
			Availability.bValidationLayerActive, Availability.bDebugUtilsActive);
	}
	auto GetVulkanDeviceLuidForTiming() -> std::optional<std::array<std::byte, 8>>
	{
		if (GRHIThread && !IsInRHIThread())
		{
			std::optional<std::array<std::byte, 8>> Result;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				Result = GetVulkanDeviceLuidForTiming();
			});
			return Result;
		}
		const auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
		if (!Device) return std::nullopt;
		const auto Properties = Device->GetGpu().getProperties2<vk::PhysicalDeviceProperties2,
			vk::PhysicalDeviceIDProperties>(GetVulkanTestDispatcher());
		const auto& Id = Properties.get<vk::PhysicalDeviceIDProperties>();
		if (!Id.deviceLUIDValid) return std::nullopt;
		std::array<std::byte, 8> Result;
		static_assert(Result.size() == VK_LUID_SIZE);
		std::memcpy(Result.data(), Id.deviceLUID.data(), Result.size());
		return Result;
	}

	auto RunVulkanComputeGateForTesting(
		const std::function<void(const std::function<void()>&)>& Test) -> void
	{
		auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
		require(Device.GetComputeQueue());
		auto& Compute = *Device.GetComputeQueue();
		require(&Compute != Device.GetGraphicsQueue() && Device.SupportsTimelineSemaphores());
		vk::Semaphore Gate;
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
			CheckRHIExecutionThread();
			vk::SemaphoreTypeCreateInfo Type(vk::SemaphoreType::eTimeline, 0);
			vk::SemaphoreCreateInfo Info;
			Info.setPNext(&Type);
			Gate = Device.GetHandle().createSemaphore(Info, nullptr, GetVulkanTestDispatcher());
		});
		bool bReleased = false;
		const std::function<void()> Release = [&] {
			if (bReleased) return;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				const vk::SemaphoreSignalInfo Signal(Gate, 1);
				if (Device.GetGpuProperties().apiVersion >= VK_API_VERSION_1_2)
					Device.GetHandle().signalSemaphore(Signal, GetVulkanTestDispatcher());
				else Device.GetHandle().signalSemaphoreKHR(Signal, GetVulkanTestDispatcher());
			});
			bReleased = true;
		};
		auto Cleanup = [&] {
			Release();
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				Compute.GetHandle().waitIdle(GetVulkanTestDispatcher());
				Device.GetHandle().destroySemaphore(Gate, nullptr, GetVulkanTestDispatcher());
			});
		};
		try
		{
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				const uint64 Value = 1;
				const vk::PipelineStageFlags Stage = vk::PipelineStageFlagBits::eAllCommands;
				vk::TimelineSemaphoreSubmitInfo Timeline;
				Timeline.setWaitSemaphoreValues(Value);
				vk::SubmitInfo Submit;
				Submit.setPNext(&Timeline).setWaitSemaphores(Gate).setWaitDstStageMask(Stage);
				Compute.GetHandle().submit(Submit, {}, GetVulkanTestDispatcher());
			});
			Test(Release);
		}
		catch (...)
		{
			Cleanup();
			throw;
		}
		Cleanup();
	}
}
