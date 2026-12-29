#include "VulkanDiagnostics.h"

#include "VulkanCommandBuffer.h"
#include "VulkanDevice.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		auto BoundUtf8(std::string_view Text) -> std::array<char, 256>
		{
			std::array<char, 256> Buffer{};
			size_t End = std::min(Text.size(), Buffer.size() - 1);
			if (End < Text.size())
				while (End > 0
					&& (static_cast<unsigned char>(Text[End]) & 0xc0u) == 0x80u)
					--End;
			if (End != 0) std::memcpy(Buffer.data(), Text.data(), End);
			return Buffer;
		}

		auto WriteLabel(auto Write, vk::CommandBuffer Handle,
			std::string_view Name) -> void
		{
			const auto BoundedName = BoundUtf8(Name);
			const VkDebugUtilsLabelEXT Label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
				nullptr, BoundedName.data(), {0.18f, 0.55f, 0.95f, 1.0f}};
			Write(static_cast<VkCommandBuffer>(Handle), &Label);
		}
	}

	auto FVulkanDevice::LoadDebugMarkers() -> void
	{
		const VkDevice NativeDevice = static_cast<VkDevice>(Device);
		SetObjectName = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
			vkGetDeviceProcAddr(NativeDevice, "vkSetDebugUtilsObjectNameEXT"));
		BeginCommandLabel = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
			vkGetDeviceProcAddr(NativeDevice, "vkCmdBeginDebugUtilsLabelEXT"));
		EndCommandLabel = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
			vkGetDeviceProcAddr(NativeDevice, "vkCmdEndDebugUtilsLabelEXT"));
		InsertCommandLabel = reinterpret_cast<PFN_vkCmdInsertDebugUtilsLabelEXT>(
			vkGetDeviceProcAddr(NativeDevice, "vkCmdInsertDebugUtilsLabelEXT"));
	}

	auto FVulkanDevice::NameObjectRaw(
		vk::ObjectType Type, uint64 Handle, std::string_view Name) -> void
	{
		const auto BoundedName = BoundUtf8(Name);
		VkDebugUtilsObjectNameInfoEXT Info{
			VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr,
			static_cast<VkObjectType>(Type), Handle, BoundedName.data()};
		SetObjectName(static_cast<VkDevice>(Device), &Info);
	}

	auto FVulkanDevice::MakeDebugName(std::string_view Role, const char* Name) -> std::string
	{
		if (!SetObjectName) return {};
		return Name ? std::string(Name) : MakeInternalName(Role);
	}

	auto FVulkanDevice::MakeInternalName(std::string_view Role) -> std::string
	{
		const uint64 Index = NextInternalNameIndex.fetch_add(
			1, std::memory_order_relaxed) + 1;
		return std::format("Durin.{}.{}", Role, Index);
	}

	auto FVulkanCommandBuffer::InsertDebugLabel(FName Name) -> void
	{
		if (!Device.InsertCommandLabel || Name.IsNone()) return;
		char Buffer[FName::StringBufferSize];
		size_t Length = 0;
		require(Name.TryWriteString(Buffer, Length));
		WriteLabel(Device.InsertCommandLabel, Handle, std::string_view(Buffer, Length));
	}

	auto FVulkanCommandBuffer::BeginDebugLabel(const FRHIBreadcrumbData& Event) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		if (!Device.BeginCommandLabel || !Device.EndCommandLabel) return;
		std::string Scratch;
		WriteLabel(Device.BeginCommandLabel, Handle, Event.Render(Scratch));
		++DebugLabelDepth;
	}

	auto FVulkanCommandBuffer::EndDebugLabel() -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		if (DebugLabelDepth == 0) return;
		Device.EndCommandLabel(static_cast<VkCommandBuffer>(Handle));
		--DebugLabelDepth;
	}

	VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDebugUtilsCallback(
		VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
		VkDebugUtilsMessageTypeFlagsEXT,
		const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
		void*)
	{
		static thread_local bool InsideCallback = false;
		if (InsideCallback) return VK_FALSE;
		struct FRecursionScope
		{
			FRecursionScope() { InsideCallback = true; }
			~FRecursionScope() { InsideCallback = false; }
		} RecursionScope;

		constexpr size_t MaximumMessageBytes = 4096;
		const char* Text = CallbackData && CallbackData->pMessage ? CallbackData->pMessage : "<no message>";
		size_t Length = 0;
		while (Length < MaximumMessageBytes && Text[Length] != '\0') ++Length;
		const std::string_view Message(Text, Length);
		switch (Severity)
		{
		case VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT:
			DURIN_ERROR("Vulkan diagnostic: {}", Message);
			break;
		case VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT:
			DURIN_WARN("Vulkan diagnostic: {}", Message);
			break;
		default:
			DURIN_TRACE("Vulkan diagnostic: {}", Message);
			break;
		}
		return VK_FALSE;
	}
} // namespace Durin::VulkanRHI
