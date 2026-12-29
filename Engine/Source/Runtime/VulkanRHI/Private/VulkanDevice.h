#pragma once

#include "Backend/RHIShaderCache.h"
#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHICompletion.h"

#include "RHIDefinitions.h"
#include "VulkanMemory.h"
#include "VulkanExtensions.h"

namespace Durin::VulkanRHI
{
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

		auto ReleaseResources(bool bDeleteImmediately = false) -> void;

		// Teardown only, after all native consumers have stopped.
		auto Clear() -> void;

	private:
		struct FEntry
		{
			EType Type;
			uint64 Handle;
			FVulkanAllocation Allocation;
		};

		using FDeletionBatch = std::vector<FEntry>;

		void Enqueue(EType Type, uint64 Handle, const FVulkanAllocation& Allocation = {});

		void ReleaseBatch(FDeletionBatch& Batch) const;

		FVulkanDevice* Device;

		std::mutex Mutex;
		FDeletionBatch Incoming;
		struct FRecordingUse
		{
			uint32 Count = 0;
			bool bDeletePending = false;
		};
		std::unordered_map<VkPipeline, FRecordingUse> RecordedPipelines;
		// Written by ordered tasks, drained after device consumers stop.
		std::vector<FDeletionBatch> Quarantine;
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

		auto WaitUntilIdle() const -> void;

		template<typename HandleType>
		auto NameObject(HandleType Handle, std::string_view Name) -> void
		{
			if (!Handle || !SetObjectName || Name.empty()) return;
			using NativeType = typename HandleType::NativeType;
			const NativeType NativeHandle = static_cast<NativeType>(Handle);
			uint64 Value = 0;
			if constexpr (std::is_pointer_v<NativeType>)
				Value = reinterpret_cast<uint64>(NativeHandle);
			else
				Value = static_cast<uint64>(NativeHandle);
			NameObjectRaw(HandleType::objectType, Value, Name);
		}

		template<typename HandleType>
		auto NameInternalObject(HandleType Handle, std::string_view Role, std::string_view Name = {}) -> void
		{
			if (!Handle || !SetObjectName) return;
			if (Name.empty()) NameObject(Handle, MakeInternalName(Role));
			else NameObject(Handle, Name);
		}

		template<typename HandleType, typename... Args>
		auto NameObjectf(HandleType Handle, std::format_string<Args...> Format, Args&&... Values) -> void
		{
			if (Handle && SetObjectName)
				NameObject(Handle, std::format(Format, std::forward<Args>(Values)...));
		}

		auto MakeDebugName(std::string_view Role, const char* Name = nullptr) -> std::string;

		auto GetHandle() const -> vk::Device;

		auto GetGpu() const -> vk::PhysicalDevice;

		auto GetGpuProperties() const -> const vk::PhysicalDeviceProperties& { return GpuProps; }
		auto GetQueueFamilyProperties(uint32 FamilyIndex) const
			-> const vk::QueueFamilyProperties&
		{
			check(FamilyIndex < QueueFamilyProps.size());
			return QueueFamilyProps[FamilyIndex];
		}

		auto GetRenderPassManager() const -> FVulkanRenderPassManager&;

		auto GetImmediateContext() const -> FVulkanCommandListContext*;
		auto GetQueueContext(FRHIQueueId Id) const -> FVulkanCommandListContext*;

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
		auto GetPhysicalQueues() const -> const std::vector<FVulkanQueue*>& { return PhysicalQueues; }
		bool UsesInterruptThread() const { return InterruptThread != nullptr; }
		void KickInterruptThread();
		auto PollQueues() const -> void;
		auto WaitForUses(const FRHIRetirementPrerequisites& Uses) const -> void;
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

		auto GetCurrentFrame() -> FVulkanFrame&;
		auto SetCurrentFrameIndex(uint32 FrameIndex) -> void;
		auto NotifyDeleted_Image(vk::Image Image) -> void;
		auto NotifyDeleted_GraphicsPipeline(
			FVulkanGraphicsPipelineState* PipelineState) -> void;
		auto NotifyDeleted_ComputePipeline(
			FVulkanComputePipelineState* PipelineState) -> void;

	private:
		auto LoadDebugMarkers() -> void;
		auto MakeInternalName(std::string_view Role) -> std::string;
		auto NameObjectRaw(vk::ObjectType Type, uint64 Handle, std::string_view Name) -> void;
		PFN_vkSetDebugUtilsObjectNameEXT SetObjectName = nullptr;
		std::atomic<uint64> NextInternalNameIndex = 0;
		auto Destroy() -> void;

	public:
		FVulkanDynamicRHI* RHI;

		vk::Device Device;
		PFN_vkCmdBeginDebugUtilsLabelEXT BeginCommandLabel = nullptr;
		PFN_vkCmdEndDebugUtilsLabelEXT EndCommandLabel = nullptr;
		PFN_vkCmdInsertDebugUtilsLabelEXT InsertCommandLabel = nullptr;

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

		FRHIShaderCache ShaderCache;
		FVulkanPipelineStateCacheManager* PipelineStateCache = nullptr;

		FVulkanDescriptorPoolsManager* DescriptorPoolsManager = nullptr;

		FVulkanDescriptorSetLayoutCache* DescriptorSetCache = nullptr;

		std::array<FVulkanFrame*, FrameInFlight> Frames = {};
		uint32 CurrentFrameIndex = 0;

		FVulkanQueue* GraphicsQueue = nullptr;
		FRHIQueueCapabilities QueueCapabilities;

		FVulkanQueue* ComputeQueue = nullptr;

		std::vector<std::string> DeviceExtensions;

		bool bSupportsSwapchainMaintenance1 = false;
		bool bSupportsShaderDrawParameters = false;
		bool bSupportsSynchronization2 = false;

		int32 GraphicsQueueFamilyIndex = -1;

		int32 ComputeQueueFamilyIndex = -1;

		FVulkanCommandListContext* ImmediateContext = nullptr;
		FVulkanCommandListContext* ComputeContext = nullptr;
		std::unique_ptr<FVulkanSubmissionCoordinator> SubmissionCoordinator;

		EGpuVendorId VendorId = EGpuVendorId::Unknown;

		FDeferredDeletionQueue DeferredDeletionQueue;
	};
} // namespace Durin::VulkanRHI
