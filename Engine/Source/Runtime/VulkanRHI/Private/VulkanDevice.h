#pragma once

#include "Backend/RHIShaderCache.h"
#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHICompletion.h"

#include "RHIDefinitions.h"
#include "RHIPipelineCreation.h"
#include "VulkanMemory.h"
#include "VulkanExtensions.h"

namespace Durin::VulkanRHI
{
	class IVulkanSubmissionObserver;
	class FVulkanSubmissionCoordinator;
	class FVulkanInterruptThread;
	struct FVulkanQueueFamilyCandidate
	{
		vk::QueueFlags Flags;
		uint32 QueueCount = 0;
		bool bSupportsPlatformPresentation = false;
	};

	enum class EVulkanComputeQueuePolicy : uint8 { Disabled, Automatic, SameFamily, DedicatedFamily };

	struct FVulkanPhysicalDeviceCandidateInput
	{
		std::string DeviceName;
		vk::PhysicalDeviceType DeviceType = vk::PhysicalDeviceType::eOther;
		uint32 ApiVersion = 0;
		uint32 VendorId = 0;
		uint32 DeviceId = 0;
		uint32 MaxImageDimension2D = 0;
		uint32 MaxImageDimensionCube = 0;
		uint32 MaxImageArrayLayers = 0;
		std::array<uint32, 3> MaxComputeWorkGroupCount = {};
		bool bFillModeNonSolid = false;
		bool bIndependentBlend = false;
		bool bShaderDrawParameters = false;
		bool bSynchronization2Feature = false;
		bool bTimelineSemaphoreFeature = false;
		vk::DriverId DriverId{};
		EVulkanComputeQueuePolicy ComputeQueuePolicy = EVulkanComputeQueuePolicy::Disabled;
		bool bSwapchainMaintenanceFeature = false;
		bool bHasSwapchainMaintenanceInstanceDependencies = false;
		bool bRequirePortabilitySubset = false;
		bool bEventsFeature = true;
		bool bRequirePresentation = true;
		std::vector<std::string> AvailableExtensions;
		std::vector<FVulkanQueueFamilyCandidate> QueueFamilies;
	};

	struct FVulkanPhysicalDeviceCandidateEvaluation
	{
		// Human-readable startup diagnostics; callers do not parse these reasons.
		std::vector<std::string> RejectionReasons;
		std::vector<std::string> EnabledExtensions;
		int32 GraphicsPresentQueueFamilyIndex = -1;
		int32 ComputeQueueFamilyIndex = -1;
		uint32 ComputeQueueIndex = 0;
		bool bEnableShaderDrawParameters = false;
		bool bEnableCalibratedTimestamps = false;
		bool bEnableTimelineSemaphores = false;
		bool bFenceEndOfPipe = false;
		bool bEnableSynchronization2 = false;
		bool bEnableEvents = true;
		bool bEnableSwapchainMaintenance1 = false;

		auto IsSuitable() const -> bool { return RejectionReasons.empty(); }
	};

	VULKANRHI_API auto EvaluateVulkanPhysicalDeviceCandidate(
		const FVulkanPhysicalDeviceCandidateInput& Input)
		-> FVulkanPhysicalDeviceCandidateEvaluation;
	VULKANRHI_API auto IsVulkanPhysicalDeviceCandidatePreferred(
		const FVulkanPhysicalDeviceCandidateInput& Left,
		const FVulkanPhysicalDeviceCandidateInput& Right) -> bool;

	class FVulkanDevice;
	class FVulkanDynamicRHI;
	class FVulkanQueue;
	class FVulkanCommandListContext;
	class FVulkanRenderPassManager;
	class FVulkanPipelineStateCacheManager;
	class FVulkanGraphicsPipelineState;
	class FVulkanComputePipelineState;
	class FVulkanFrame;
	class FVulkanDescriptorPoolsManager;
	class FVulkanDescriptorSetLayoutCache;
	class FVulkanTransferArena;
	class FVulkanUniformBufferPool;
	class FVulkanDynamicBufferPool;
	class FVulkanGPUTimingManager;

	// Releases native handles in batch order after all physical queues retire.
	class FDeferredDeletionQueue
	{
	public:
		// Identifies the Vulkan handle category stored for deferred destruction.
		enum class EType
		{
			RenderPass,
			Buffer,
			BufferView,
			Image,
			ImageView,
			Pipeline,
			PipelineLayout,
			Framebuffer,
			DescriptorSetLayout,
			DescriptorSet,
			DescriptorPool,
			Sampler,
			Semaphore,
			ShaderModule,
			Event,
			ResourceAllocation,
			DeviceMemoryAllocation,
			BufferSuballocation,
			AccelerationStructure,
			BindlessHandle,
		};

		explicit FDeferredDeletionQueue(FVulkanDevice* InDevice);

		// A queue marker cannot cover a recording that has yet to be submitted.
		void PinPipeline(VkPipeline Pipeline);
		void UnpinPipeline(VkPipeline Pipeline);

		template<typename T>
		auto EnqueueResource(EType Type, T Handle) -> void
		{
			static_assert(sizeof(T) <= sizeof(uint64), "Vulkan resource handle type size too large.");
			// Convert cpp-style handle to c-style handle
			typename T::NativeType RawHandle = static_cast<typename T::NativeType>(Handle);
			Enqueue(Type, reinterpret_cast<uint64>(RawHandle));
		}

		template<typename T>
		auto EnqueueResource(EType Type, T Handle, const FVulkanAllocation& Allocation) -> void
		{
			static_assert(sizeof(T) <= sizeof(uint64), "Vulkan resource handle type size too large.");
			// Convert cpp-style handle to c-style handle
			typename T::NativeType RawHandle = static_cast<typename T::NativeType>(Handle);
			Enqueue(Type, reinterpret_cast<uint64>(RawHandle), Allocation);
		}

		VULKANRHI_API auto ReleaseResources(bool bDeleteImmediately = false) -> void;

		// Teardown only, after all native consumers have stopped.
		auto Clear() -> void;

	private:
		struct FEntry
		{
			EType Type;
			uint64 Handle;
			FVulkanAllocation Allocation;
		};

		struct FDeletionBatch
		{
			std::vector<FEntry> Entries;
			// Diagnostic only. Queue events govern native destruction.
			uint64 MinGraphicsToken = UINT64_MAX;
		};

		void Enqueue(EType Type, uint64 Handle, const FVulkanAllocation& Allocation = {});

		auto ReleaseResourceImmediately(std::vector<FEntry>& InEntries) const -> void;

		FVulkanDevice* Device;

		std::mutex Mutex;
		FDeletionBatch Incoming;
		struct FRecordingUse
		{
			uint32 Count = 0;
			bool bDeletePending = false;
		};
		std::unordered_map<VkPipeline, FRecordingUse> RecordedPipelines;
		friend struct FVulkanPipelineCacheTestAccess;
		// Written by ordered tasks, drained after device consumers stop.
		std::vector<FDeletionBatch> Quarantine;
		void ReleaseBatch(FDeletionBatch& Batch);
	};

	// Owns the selected physical/logical device and all device-scoped backend services.
	class FVulkanDevice
	{
	public:
		FVulkanDevice(
			FVulkanDynamicRHI* InRHI,
			vk::PhysicalDevice InGpu,
			FVulkanPhysicalDeviceCandidateEvaluation InEvaluation);

		~FVulkanDevice();

		auto InitGpu(uint32 EnabledInstanceExtensionCount) -> void;

		auto CreateDevice() -> void;

		auto ValidatePresentSupport(vk::SurfaceKHR InSurface) const -> bool;

		VULKANRHI_API auto WaitUntilIdle() const -> void;

		VULKANRHI_API auto GetHandle() const -> vk::Device;
		auto GetRHI() const -> FVulkanDynamicRHI& { return *RHI; }

		VULKANRHI_API auto GetGpu() const -> vk::PhysicalDevice;

		auto GetGpuProperties() const -> const vk::PhysicalDeviceProperties& { return GpuProps; }
		auto GetQueueFamilyProperties(uint32 FamilyIndex) const
			-> const vk::QueueFamilyProperties&
		{
			check(FamilyIndex < QueueFamilyProps.size());
			return QueueFamilyProps[FamilyIndex];
		}

		auto GetRenderPassManager() const -> FVulkanRenderPassManager&;

		VULKANRHI_API auto GetImmediateContext() const -> FVulkanCommandListContext*;
		VULKANRHI_API auto GetQueueContext(FRHIQueueId Id) const -> FVulkanCommandListContext*;

		auto SupportsSwapchainMaintenance1() const -> bool { return bSupportsSwapchainMaintenance1; }
		auto SupportsShaderDrawParameters() const -> bool { return bSupportsShaderDrawParameters; }
		auto SupportsSynchronization2() const -> bool { return bSupportsSynchronization2; }
		auto SupportsCalibratedTimestamps() const -> bool { return bSupportsCalibratedTimestamps; }
		auto BatchTransitions() const -> bool { return bBatchTransitions; }
		auto UseMinimalSubmits() const -> bool { return bMinimalSubmits; }
		auto RequiresEndOfPipeFence() const -> bool { return bFenceEndOfPipe; }
		auto SupportsTimelineSemaphores() const -> bool { return bSupportsTimelineSemaphores; }
		auto GetComputeQueue() const -> FVulkanQueue* { return ComputeQueue; }

		auto GetGraphicsQueue() const -> FVulkanQueue* { return GraphicsQueue; }
		auto GetQueueCapabilities() const -> const FRHIQueueCapabilities& { return QueueCapabilities; }
		auto FindQueue(FRHIQueueId Id) const -> FVulkanQueue*;
		auto GetPhysicalQueues() const -> std::span<FVulkanQueue* const> { return PhysicalQueues; }
		bool UsesInterruptThread() const { return InterruptThread != nullptr; }
		void KickInterruptThread();
		VULKANRHI_API auto PollQueues() const -> void;
		auto WaitForUses(const FRHIRetirementPrerequisites& Uses) const -> void;
		VULKANRHI_API void SetSubmissionObserver(IVulkanSubmissionObserver* InObserver);
		auto GetSubmissionObserver() const -> IVulkanSubmissionObserver* { return SubmissionObserver; }
		auto GetSubmissionCoordinator() const -> FVulkanSubmissionCoordinator& { return *SubmissionCoordinator; }
		auto GetMemoryManager() -> FVulkanMemoryManager& { return MemoryManager; }

		auto GetFenceManager() -> FVulkanFenceManager& { return FenceManager; }
		auto GetUploadArena() -> FVulkanTransferArena& { return *UploadArena; }
		auto GetDynamicBufferPool() -> FVulkanDynamicBufferPool& { return *DynamicBufferPool; }
		auto GetUniformBufferPool() -> FVulkanUniformBufferPool&
		{ return *UniformBufferPool; }
		auto GetReadbackArena() -> FVulkanTransferArena& { return *ReadbackArena; }
		auto GetGPUTimingManager() -> FVulkanGPUTimingManager& { return *GPUTimingManager; }

		auto GetShaderCache() -> FRHIShaderCache& { return ShaderCache; }
		auto GetPipelineStateCache() const -> FVulkanPipelineStateCacheManager& { return *PipelineStateCache; }

		auto GetDescriptorPoolsManager() const -> FVulkanDescriptorPoolsManager& { return *DescriptorPoolsManager; }

		auto GetDescriptorSetLayoutCache() const -> FVulkanDescriptorSetLayoutCache& { return *DescriptorSetCache; }

		auto GetDeferredDeletionQueue() -> FDeferredDeletionQueue& { return DeferredDeletionQueue; }

		VULKANRHI_API auto GetCurrentFrame() -> FVulkanFrame&;
		auto SetCurrentFrameIndex(uint32 FrameIndex) -> void;
		auto GetPipelineCacheStatistics() const -> FRHIPipelineCacheStatistics
		{
			std::lock_guard Lock(PipelineCacheStatisticsMutex);
			auto Result = PipelineCacheStatistics;
			const auto ComputeSets = ComputeSetCount.load(std::memory_order_relaxed);
			Result.DescriptorSnapshots.Misses += ComputeSets;
			Result.DescriptorSnapshots.NativeCreations += ComputeSets;
			Result.DescriptorAllocations += ComputeSets;
			Result.DescriptorSnapshots.Hits += GraphicsSetHits.load(std::memory_order_relaxed);
			return Result;
		}
		void RecordComputeSets(size_t Count) { ComputeSetCount.fetch_add(Count, std::memory_order_relaxed); }
		void RecordGraphicsSetHit() { GraphicsSetHits.fetch_add(1, std::memory_order_relaxed); }
		// Descriptor-cache operations compose on replay; recursive ownership lets
		// their nested accounting remain one coherent snapshot transaction.
		class FPipelineStatisticsAccess : public std::unique_lock<std::recursive_mutex>
		{
		public:
			explicit FPipelineStatisticsAccess(FVulkanDevice& Owner)
				: std::unique_lock<std::recursive_mutex>(Owner.PipelineCacheStatisticsMutex),
				Statistics(Owner.PipelineCacheStatistics) {}
			auto Get() const -> FRHIPipelineCacheStatistics& { return Statistics; }
		private:
			FRHIPipelineCacheStatistics& Statistics;
		};
		auto AccessPipelineCacheStatistics() -> FPipelineStatisticsAccess
		{
			return FPipelineStatisticsAccess(*this);
		}
		auto ResetPipelineCacheStatistics() -> void;
		VULKANRHI_API auto ReserveCacheMetadata(uint64 Bytes) -> std::shared_ptr<void>;
		auto ReserveNativeMetadata(uint64 Bytes) -> std::shared_ptr<void> { return NativeMetadata.Reserve(Bytes); }
		auto GetCacheMetadataBytes() const -> uint64 { return CacheMetadata.GetUsedBytes(); }

		auto NotifyDeleted_Image(vk::Image Image) -> void;
		auto NotifyDeleted_GraphicsPipeline(
			FVulkanGraphicsPipelineState* PipelineState) -> void;
		auto NotifyDeleted_ComputePipeline(
			FVulkanComputePipelineState* PipelineState) -> void;

	private:
		auto Destroy() -> void;

	public:
		FVulkanDynamicRHI* RHI;

		vk::Device Device;

		vk::PhysicalDevice Gpu;

		vk::PhysicalDeviceProperties GpuProps;

		std::vector<vk::QueueFamilyProperties> QueueFamilyProps;

		FVulkanMemoryManager MemoryManager;

		FVulkanFenceManager FenceManager;
		bool bSupportsCalibratedTimestamps = false;
		bool bBatchTransitions = true;
		bool bMinimalSubmits = true;
		bool bSupportsTimelineSemaphores = false;
		bool bFenceEndOfPipe = false;
		uint32 ComputeQueueIndex = 0;
		// Owns each physical queue once; role pointers may alias these entries.
		std::vector<FVulkanQueue*> PhysicalQueues;
		std::unique_ptr<FVulkanInterruptThread> InterruptThread;
		FVulkanTransferArena* UploadArena = nullptr;
		FVulkanUniformBufferPool* UniformBufferPool = nullptr;
		FVulkanDynamicBufferPool* DynamicBufferPool = nullptr;
		FVulkanTransferArena* ReadbackArena = nullptr;
		FVulkanGPUTimingManager* GPUTimingManager = nullptr;

		FVulkanRenderPassManager* RenderPassManager = nullptr;

		FRHIShaderCache ShaderCache;
		FVulkanPipelineStateCacheManager* PipelineStateCache = nullptr;

		FVulkanDescriptorPoolsManager* DescriptorPoolsManager = nullptr;

		FVulkanDescriptorSetLayoutCache* DescriptorSetCache = nullptr;

		std::array<FVulkanFrame*, FrameInFlight> Frames = {};
		uint32 CurrentFrameIndex = 0;

		friend struct FVulkanPipelineCacheTestAccess;
		FRHIPipelineMetadataTracker CacheMetadata;
		FRHIPipelineMetadataTracker NativeMetadata;
		FRHIPipelineCacheStatistics PipelineCacheStatistics;
		std::atomic<uint64> ComputeSetCount{0};
		std::atomic<uint64> GraphicsSetHits{0};
		mutable std::recursive_mutex PipelineCacheStatisticsMutex;

		FVulkanQueue* GraphicsQueue = nullptr;
		FRHIQueueCapabilities QueueCapabilities;

		FVulkanQueue* ComputeQueue = nullptr;

		std::vector<std::string> DeviceExtensions;

		bool bSupportsSwapchainMaintenance1 = false;
		bool bSupportsShaderDrawParameters = false;
		bool bSupportsSynchronization2 = false;
		bool bSupportsEvents = true;

		int32 GraphicsQueueFamilyIndex = -1;

		int32 ComputeQueueFamilyIndex = -1;

		FVulkanCommandListContext* ImmediateContext = nullptr;
		FVulkanCommandListContext* ComputeContext = nullptr;
		IVulkanSubmissionObserver* SubmissionObserver = nullptr;
		std::unique_ptr<FVulkanSubmissionCoordinator> SubmissionCoordinator;

		EGpuVendorId VendorId = EGpuVendorId::Unknown;

		FDeferredDeletionQueue DeferredDeletionQueue;
	};
} // namespace Durin::VulkanRHI
