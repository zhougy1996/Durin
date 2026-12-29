#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "DynamicRHI.h"
#include "VulkanRHIAPI.h"

namespace Durin::VulkanRHI
{
	// Opt-in measurements on the serial RHI replay thread. No clock reads on normal runs.
	struct FVulkanDescriptorTimings
	{
		enum EPhase { PoolLookup, Allocate, Prepare, Update, Bind, Count };
		uint64 Calls[Count]{};
		uint64 Nanoseconds[Count]{};
	};
	VULKANRHI_API auto ExchangeDescriptorTimings(bool Enable) -> FVulkanDescriptorTimings;

	class FVulkanDescriptorTimer
	{
	public:
#if DURIN_BUILD_SHIPPING
		explicit FVulkanDescriptorTimer(FVulkanDescriptorTimings::EPhase) {}
#else
		explicit FVulkanDescriptorTimer(FVulkanDescriptorTimings::EPhase InPhase) : Phase(InPhase)
		{
			if (Active) Start = FClock::now();
		}
		~FVulkanDescriptorTimer()
		{
			if (!Active) return;
			++Active->Calls[Phase];
			Active->Nanoseconds[Phase] += std::chrono::duration_cast<std::chrono::nanoseconds>(FClock::now() - Start).count();
		}
		static thread_local FVulkanDescriptorTimings* Active;
	private:
		using FClock = std::chrono::steady_clock;
		FClock::time_point Start;
		FVulkanDescriptorTimings::EPhase Phase;
#endif
	};

	struct FVulkanDiagnosticAvailability
	{
		bool bRequested = false;
		bool bDebugUtilsSupported = false;
		bool bDebugUtilsActive = false;
		bool bValidationLayerSupported = false;
		bool bValidationLayerActive = false;
		bool bMessengerActive = false;
	};

	// Centralizes optional VK_EXT_debug_utils device dispatch.
	class VULKANRHI_API FVulkanDebugUtils
	{
	public:
		auto SetExtensionActive(bool bActive) -> void;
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
		bool bExtensionActive = false;
		std::atomic<uint64> NextInternalNameIndex = 0;
	};

	VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDebugUtilsCallback(
		VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
		VkDebugUtilsMessageTypeFlagsEXT,
		const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
		void*);

	// Selects the backend-private VMA placement and CPU access policy.
	enum class EVulkanAllocationClassCandidate : uint8
	{
		DeviceLocal,
		DynamicUpload,
		TransferUpload,
		TransferReadback,
		Count
	};

	struct FVulkanAllocationCandidateStatistics
	{
		static constexpr uint32 SizeBucketCount = 16;

		uint64 AllocationCount = 0;
		uint64 AllocationFailureCount = 0;
		uint64 DedicatedAllocationCount = 0;
		uint64 RequestedBytes = 0;
		uint64 ActualBytes = 0;
		uint64 LiveAllocationCount = 0;
		uint64 LiveBytes = 0;
		uint64 PeakLiveBytes = 0;
		uint64 PeakAllocationBytes = 0;
		uint64 ArenaCapacityBytes = 0;
		uint64 ArenaLiveBytes = 0;
		uint64 ArenaHighWaterBytes = 0;
		uint64 ArenaReuseCount = 0;
		uint64 ArenaOverflowCount = 0;
		uint64 ArenaOversizeCount = 0;
		uint64 ArenaWaitCount = 0;
		std::array<uint64, SizeBucketCount> SizeBuckets = {};
	};

	// Captures the pre-M4 allocation, transfer, wait, reuse, and retirement baseline.
	struct FVulkanMemoryBaselineStatistics
	{
		static constexpr uint32 AllocationClassCount =
			static_cast<uint32>(EVulkanAllocationClassCandidate::Count);
		static constexpr uint32 MaxMemoryHeaps = 16;

		std::array<FVulkanAllocationCandidateStatistics, AllocationClassCount>
			AllocationClasses = {};
		uint64 UploadOperationCount = 0;
		uint64 UploadBytes = 0;
		uint64 PeakUploadBytesPerFrame = 0;
		uint64 ReadbackOperationCount = 0;
		uint64 ReadbackBytes = 0;
		uint64 PeakReadbackBytesPerFrame = 0;
		uint64 FrameFenceWaitCount = 0;
		uint64 FrameFenceWaitNanoseconds = 0;
		uint64 CommandBufferAllocationCount = 0;
		uint64 CommandBufferReuseCount = 0;
		uint64 DescriptorPoolCount = 0;
		uint64 DescriptorPoolSetCapacity = 0;
		uint64 DescriptorAllocatedSetCount = 0;
		uint64 DescriptorPeakAllocatedSetCount = 0;
		uint64 DeferredDeletePendingCount = 0;
		uint64 DeferredDeleteHighWater = 0;
		uint64 DeferredDeleteReleasedCount = 0;
		uint64 DeferredDeleteMaxGraphicsTokenLag = 0;
		uint32 HeapCount = 0;
		std::array<uint64, MaxMemoryHeaps> HeapUsageBytes = {};
		std::array<uint64, MaxMemoryHeaps> HeapBudgetBytes = {};
	};

	// Serializes diagnostic updates from RHI and cross-thread deletion producers.
	class VULKANRHI_API FVulkanMemoryBaselineTracker
	{
	public:
		auto BeginFrame() -> void;
		auto RecordAllocation(EVulkanAllocationClassCandidate Candidate,
			uint64 RequestedBytes, uint64 ActualBytes, bool bDedicated) -> void;
		auto RecordAllocationFailure(EVulkanAllocationClassCandidate Candidate) -> void;
		auto RecordAllocationFreed(EVulkanAllocationClassCandidate Candidate,
			uint64 ActualBytes) -> void;
		auto RecordArenaPageAllocated(EVulkanAllocationClassCandidate Candidate,
			uint64 Bytes) -> void;
		auto RecordArenaPageFreed(EVulkanAllocationClassCandidate Candidate,
			uint64 Bytes) -> void;
		auto RecordArenaRangeAllocated(EVulkanAllocationClassCandidate Candidate,
			uint64 Bytes, bool bReuse, bool bOversize) -> void;
		auto RecordArenaRangeReclaimed(EVulkanAllocationClassCandidate Candidate,
			uint64 Bytes) -> void;
		auto RecordArenaOverflow(EVulkanAllocationClassCandidate Candidate) -> void;
		auto RecordUpload(uint64 Bytes) -> void;
		auto RecordReadback(uint64 Bytes) -> void;
		auto RecordFrameFenceWait(uint64 Nanoseconds) -> void;
		auto RecordCommandBufferAllocation() -> void;
		auto RecordCommandBufferReuse() -> void;
		auto RecordDescriptorPoolCreated(uint64 SetCapacity) -> void;
		auto RecordDescriptorPoolDestroyed(
			uint64 SetCapacity, uint64 AllocatedSetCount) -> void;
		auto RecordDescriptorSetsAllocated(uint64 SetCount) -> void;
		auto RecordDescriptorPoolReset(uint64 ReleasedSetCount) -> void;
		auto RecordDeferredDeleteEnqueued() -> void;
		auto RecordDeferredDeletesReleased(uint64 Count, uint64 MaxGraphicsTokenLag) -> void;
		auto RecordHeapBudgets(std::span<const uint64> UsageBytes,
			std::span<const uint64> BudgetBytes) -> void;

		auto Snapshot() const -> FVulkanMemoryBaselineStatistics;
		auto ResetCounters() -> void;

		static auto SaturatingAdd(uint64 Left, uint64 Right) -> uint64;

	private:
		mutable std::mutex Mutex;
		void FlushDescriptorAllocations() const;
		mutable std::atomic<uint64> PendingSetAllocations{0};
		mutable FVulkanMemoryBaselineStatistics Statistics;
		uint64 CurrentFrameUploadBytes = 0;
		uint64 CurrentFrameReadbackBytes = 0;
	};

	extern FVulkanMemoryBaselineTracker GVulkanMemoryBaselineTracker;

	VULKANRHI_API auto GetVulkanMemoryBaselineStatistics()
		-> FVulkanMemoryBaselineStatistics;
	VULKANRHI_API auto ResetVulkanMemoryBaselineStatistics() -> void;
	VULKANRHI_API auto FormatVulkanMemoryBaselineStatistics(
		const FVulkanMemoryBaselineStatistics& Statistics) -> std::string;
	VULKANRHI_API auto GetRHIMemoryStatistics() -> FRHIMemoryStatistics;
} // namespace Durin::VulkanRHI
