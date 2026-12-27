#include "VulkanPresentationSupport.h"

#include "ApplicationCoreGlobals.h"
#include "Application/GenericApplication.h"

namespace Durin::VulkanRHI
{
	auto CreateWindowSurface(void* WindowHandle, vk::Instance Instance) -> vk::SurfaceKHR
	{
		const auto Window = GApp ? GApp->FindWindowByNativeWindowHandle(WindowHandle) : nullptr;
		if (!Window)
			throw std::runtime_error("Vulkan surface creation requires a registered application window.");

		vk::Win32SurfaceCreateInfoKHR Info;
		Info.hwnd = static_cast<HWND>(WindowHandle);
		Info.hinstance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(Info.hwnd, GWLP_HINSTANCE));
		return Instance.createWin32SurfaceKHR(Info);
	}

	auto SupportsPlatformPresentation(vk::PhysicalDevice Gpu, uint32 QueueFamilyIndex) -> bool
	{
		return Gpu.getWin32PresentationSupportKHR(QueueFamilyIndex) == vk::True;
	}
}
