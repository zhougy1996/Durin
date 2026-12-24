#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHICompletion.h"
#include "Backend/RHICompletionBackend.h"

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
	class FVulkanPipelineManager;
	class FVulkanGraphicsPipelineState;
	class FVulkanComputePipelineState;
	class FVulkanFrame;
	class FVulkanDescriptorPoolsManager;
	class FVulkanDescriptorSetLayoutCache;
	class FVulkanTransferArena;
	class FVulkanUniformBufferPool;
	class FVulkanDynamicBufferPool;
	class FVulkanGPUTimingManager;

	// Defers destruction of Vulkan handles until their queue completion token retires.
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

		// RHI owner diagnostics. Incoming handles have no batch yet.
		auto GetPendingBatchCount() const -> size_t { return Batches.size(); }

		// Teardown only, after all native consumers have stopped.
		auto Clear() -> void;

	private:
		// The graphics token is diagnostic only. One batch owns the safety boundary.
		struct FEntry
		{
			EType Type;
			uint64 CompletionToken;
			uint64 Handle;
			FVulkanAllocation Allocation;
		};

		struct FDeletionBatch
		{
			std::vector<FEntry> Entries;
			std::optional<FRHIRetirementPrerequisites> EndOfPipe;
		};

		void Enqueue(EType Type, uint64 Handle, const FVulkanAllocation& Allocation = {});

		auto ReleaseResourceImmediately(std::vector<FEntry>& InEntries) const -> void;

		FVulkanDevice* Device;

		std::mutex Mutex;
		std::vector<FEntry> Incoming;
		// Only the RHI owner seals and drains batches.
		std::deque<FDeletionBatch> Batches;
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

		auto SetupPresentQueue(vk::SurfaceKHR InSurface) -> bool;

		VULKANRHI_API auto WaitUtilIdle() const -> void;

		VULKANRHI_API auto GetHandle() const -> vk::Device;
		auto GetRHI() const -> FVulkanDynamicRHI& { return *RHI; }
		auto CreatePipelineCompileBackend() -> FRHIPipelineCompileBackend;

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

		auto GetPresentQueue() const -> FVulkanQueue* { return PresentQueue; }

		auto SupportsSwapchainMaintenance1() const -> bool { return bSupportsSwapchainMaintenance1; }
		auto SupportsShaderDrawParameters() const -> bool { return bSupportsShaderDrawParameters; }
		auto SupportsSynchronization2() const -> bool { return bSupportsSynchronization2; }
		auto SupportsCalibratedTimestamps() const -> bool { return bSupportsCalibratedTimestamps; }
		auto BatchTransitions() const -> bool { return bBatchTransitions; }
		auto UseMinimalSubmits() const -> bool { return bMinimalSubmits; }
		auto SupportsTimelineSemaphores() const -> bool { return bSupportsTimelineSemaphores; }
		auto GetComputeQueue() const -> FVulkanQueue* { return ComputeQueue; }

		auto GetGraphicsQueue() const -> FVulkanQueue* { return GraphicsQueue; }
		auto GetQueueCapabilities() const -> const FRHIQueueCapabilities& { return QueueCapabilities; }
		auto FindQueue(FRHIQueueId Id) const -> FVulkanQueue*;
		auto GetPhysicalQueues() const -> std::span<FVulkanQueue* const> { return PhysicalQueues; }
		bool UsesInterruptThread() const { return InterruptThread != nullptr; }
		void KickInterruptThread();
		void DrainSubmissions() const;
		VULKANRHI_API auto PollQueues() const -> void;
		auto WaitForUses(const FRHIRetirementPrerequisites& Uses) const -> void;
		VULKANRHI_API void SetSubmissionObserver(IVulkanSubmissionObserver* InObserver);
		auto GetSubmissionObserver() const -> IVulkanSubmissionObserver* { return SubmissionObserver; }
		auto GetSubmissionCoordinator() const -> FVulkanSubmissionCoordinator& { return *SubmissionCoordinator; }
		// Conservative native-deletion floor; payload ownership retains exact users.
		VULKANRHI_API auto GetOutstandingUses() const -> FRHIRetirementPrerequisites;

		auto GetMemoryManager() -> FVulkanMemoryManager& { return MemoryManager; }

		auto GetFenceManager() -> FVulkanFenceManager& { return FenceManager; }
		// Graphics-only compatibility path for consumers not yet migrated to use sets.
		auto GetUploadArena() -> FVulkanTransferArena& { return *UploadArena; }
		auto GetDynamicBufferPool() -> FVulkanDynamicBufferPool& { return *DynamicBufferPool; }
		auto GetUniformBufferPool() -> FVulkanUniformBufferPool&
		{ return *UniformBufferPool; }
		auto GetReadbackArena() -> FVulkanTransferArena& { return *ReadbackArena; }
		auto GetGPUTimingManager() -> FVulkanGPUTimingManager& { return *GPUTimingManager; }

		auto GetPipelineManager() const -> FVulkanPipelineManager& { return *PipelineManager; }

		auto GetDescriptorPoolsManager() const -> FVulkanDescriptorPoolsManager& { return *DescriptorPoolsManager; }

		auto GetDescriptorSetLayoutCache() const -> FVulkanDescriptorSetLayoutCache& { return *DescriptorSetCache; }

		auto GetDeferredDeletionQueue() -> FDeferredDeletionQueue& { return DeferredDeletionQueue; }

		VULKANRHI_API auto GetCurrentFrame() -> FVulkanFrame&;
		auto SetCurrentFrameIndex(uint32 FrameIndex) -> void;
		auto GetCurrentFrameIndex() const -> uint32;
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

		FVulkanPipelineManager* PipelineManager = nullptr;

		FVulkanDescriptorPoolsManager* DescriptorPoolsManager = nullptr;

		FVulkanDescriptorSetLayoutCache* DescriptorSetCache = nullptr;

		std::array<FVulkanFrame*, FrameInFlight> Frames = {};
		uint32 CurrentFrameIndex = 0;

		FRHIPipelineMetadataTracker CacheMetadata;
		FRHIPipelineMetadataTracker NativeMetadata;
		FRHIPipelineCacheStatistics PipelineCacheStatistics;
		std::atomic<uint64> ComputeSetCount{0};
		std::atomic<uint64> GraphicsSetHits{0};
		mutable std::recursive_mutex PipelineCacheStatisticsMutex;

		FVulkanQueue* GraphicsQueue = nullptr;
		FRHIQueueCapabilities QueueCapabilities;

		FVulkanQueue* ComputeQueue = nullptr;

		FVulkanQueue* TransferQueue = nullptr;

		FVulkanQueue* PresentQueue = nullptr;

		std::vector<std::string> DeviceExtensions;

		bool bSupportsSwapchainMaintenance1 = false;
		bool bSupportsShaderDrawParameters = false;
		bool bSupportsSynchronization2 = false;
		bool bSupportsEvents = true;

		int32 GraphicsQueueFamilyIndex = -1;

		int32 ComputeQueueFamilyIndex = -1;

		int32 TransferQueueFamilyIndex = -1;

		FVulkanCommandListContext* ImmediateContext = nullptr;
		FVulkanCommandListContext* ComputeContext = nullptr;
		IVulkanSubmissionObserver* SubmissionObserver = nullptr;
		std::unique_ptr<FVulkanSubmissionCoordinator> SubmissionCoordinator;

		EGpuVendorId VendorId = EGpuVendorId::Unknown;

		FDeferredDeletionQueue DeferredDeletionQueue;
	};
} // namespace Durin::VulkanRHI
