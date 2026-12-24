#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"
#include "VulkanBuffer.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;

	// Front-end reservations contain no native resources and can outlive shutdown.
	class FVulkanUniformBufferAdmission : public std::enable_shared_from_this<FVulkanUniformBufferAdmission>
	{
	public:
		struct FSlot { uint32 Page; uint64 PageSize; uint64 Offset; uint64 Size; };
		struct FReservation
		{
			FReservation() = default;
			FReservation(const FReservation&) = delete;
			auto operator=(const FReservation&) -> FReservation& = delete;
			std::shared_ptr<FVulkanUniformBufferAdmission> Owner;
			FSlot Slot{};
			VULKANRHI_API ~FReservation();
		};
		explicit FVulkanUniformBufferAdmission(uint64 InAlignment) : Alignment(InAlignment) {}
		VULKANRHI_API ~FVulkanUniformBufferAdmission();
		VULKANRHI_API auto Reserve(uint64 Size) -> std::shared_ptr<FReservation>;
	private:
		// Sorted, disjoint half-open intervals. A packed page has only its free tail.
		struct FRange { uint64 Begin, End; };
		struct FPage
		{
			uint64 Size;
			std::vector<FRange> Free;
			auto TryReserve(uint64 Bytes) -> std::optional<uint64>;
			auto Release(FRange Range) -> void;
		};
		auto Release(const FSlot& Slot) -> void;
		std::mutex Mutex;
		uint64 Alignment;
		uint64 Capacity = 0;
		std::vector<FPage> Pages;
	};

	// Recording threads and ordered updates share mapped pages. Shutdown drains producers first.
	class FVulkanUniformBufferPool
	{
	public:
		VULKANRHI_API explicit FVulkanUniformBufferPool(FVulkanDevice& InDevice);
		VULKANRHI_API ~FVulkanUniformBufferPool();
		auto Reserve(uint64 Size) -> std::shared_ptr<FVulkanUniformBufferAdmission::FReservation> { return Admission->Reserve(Size); }
		auto Upload(const FVulkanUniformBufferAdmission::FReservation& Reservation, FByteView Data)
			-> TRefCountPtr<FVulkanBuffer>;
	private:
		FVulkanDevice& Device;
		std::shared_ptr<FVulkanUniformBufferAdmission> Admission;
		std::mutex PageMutex;
		std::map<uint32, TRefCountPtr<FVulkanBuffer>> Buffers;
	};

}
