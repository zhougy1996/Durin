#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "VulkanRHIAPI.h"

namespace Durin::VulkanRHI
{
	// Centralizes optional VK_EXT_debug_utils device dispatch.
	class VULKANRHI_API FVulkanDebugUtils
	{
	public:
		auto InitializeDevice(vk::Device Device) -> void;
		auto ResetDevice() -> void;

		template<typename HandleType>
		auto NameObject(HandleType Handle, std::string_view Name) -> void
		{
			if (!Handle || Name.empty()) return;
			using NativeType = typename HandleType::NativeType;
			const NativeType NativeHandle = static_cast<NativeType>(Handle);
			uint64 Value = 0;
			if constexpr (std::is_pointer_v<NativeType>)
				Value = reinterpret_cast<uint64>(NativeHandle);
			else
				Value = static_cast<uint64>(NativeHandle);
			NameObjectRaw(HandleType::objectType, Value, Name);
		}

		// Factories run only when native naming is available.
		template<typename HandleType, typename NameFactory>
		auto NameObjectLazy(HandleType Handle, NameFactory&& MakeName) -> void
		{
			if (!Handle || !CanNameObjects()) return;
			NameObject(Handle, std::invoke(std::forward<NameFactory>(MakeName)));
		}

		auto CanNameObjects() const -> bool { return Device && SetObjectName; }
		auto InsertNameLabel(vk::CommandBuffer CommandBuffer, FName Name) -> void;
		auto BeginLabel(vk::CommandBuffer CommandBuffer,
			std::string_view Name) -> bool;
		auto EndLabel(vk::CommandBuffer CommandBuffer) -> void;
		auto MakeInternalName(std::string_view Role) -> std::string;

	private:
		auto NameObjectRaw(vk::ObjectType Type, uint64 Handle,
			std::string_view Name) -> void;

		vk::Device Device;
		PFN_vkSetDebugUtilsObjectNameEXT SetObjectName = nullptr;
		PFN_vkCmdBeginDebugUtilsLabelEXT BeginCommandLabel = nullptr;
		PFN_vkCmdEndDebugUtilsLabelEXT EndCommandLabel = nullptr;
		PFN_vkCmdInsertDebugUtilsLabelEXT InsertCommandLabel = nullptr;
		std::atomic<uint64> NextInternalNameIndex = 0;
	};

	VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDebugUtilsCallback(
		VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
		VkDebugUtilsMessageTypeFlagsEXT,
		const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
		void*);
} // namespace Durin::VulkanRHI
