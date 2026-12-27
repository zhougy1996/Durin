#include "VulkanUniformBufferPool.h"
#include "VulkanDynamicBufferPool.h"

#include "VulkanDevice.h"
#include "Backend/RHICompletionBackend.h"
#include "VulkanCompletion.h"
#include "VulkanDiagnostics.h"
#include "Profiling/Profiling.h"

#include "RHICommandList.h"
#include "Threading/RunnableThread.h"
#include "VulkanDynamicRHI.h"
#include "VulkanExtensions.h"
#include "VulkanContext.h"
#include "VulkanRenderPass.h"
#include "VulkanPipeline.h"
#include "VulkanQueue.h"
#include "VulkanSubmission.h"
#include "VulkanTransferArena.h"
#include "VulkanGPUTiming.h"
#include "VulkanDescriptorSets.h"
#include "VulkanBuffer.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	auto FVulkanDevice::ReserveCacheMetadata(uint64 Bytes) -> std::shared_ptr<void>
	{
		return CacheMetadata.Reserve(Bytes);
	}

	namespace
	{
		auto HasExtension(const std::vector<std::string>& Extensions, std::string_view Name) -> bool
		{
			return std::ranges::any_of(Extensions,
				[Name](const std::string& Extension) { return Extension == Name; });
		}

		auto DeviceTypePreference(vk::PhysicalDeviceType Type) -> uint32
		{
			switch (Type)
			{
			case vk::PhysicalDeviceType::eDiscreteGpu: return 0;
			case vk::PhysicalDeviceType::eIntegratedGpu: return 1;
			case vk::PhysicalDeviceType::eVirtualGpu: return 2;
			case vk::PhysicalDeviceType::eOther: return 3;
			case vk::PhysicalDeviceType::eCpu: return 4;
			default: return 5;
			}
		}
	}

	auto EvaluateVulkanPhysicalDeviceCandidate(
		const FVulkanPhysicalDeviceCandidateInput& Input)
		-> FVulkanPhysicalDeviceCandidateEvaluation
	{
		FVulkanPhysicalDeviceCandidateEvaluation Result;
		if (Input.ApiVersion < VK_API_VERSION_1_1)
			Result.RejectionReasons.push_back(std::format("device API version is below Vulkan 1.1 actual={} required={}", Input.ApiVersion, VK_API_VERSION_1_1));
		if (!HasExtension(Input.AvailableExtensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
			Result.RejectionReasons.emplace_back("missing platform required extension VK_KHR_swapchain");
		constexpr std::string_view PortabilitySubsetExtension =
			"VK_KHR_portability_subset";
		if (Input.bRequirePortabilitySubset
			&& !HasExtension(Input.AvailableExtensions, PortabilitySubsetExtension))
			Result.RejectionReasons.emplace_back("missing platform required extension VK_KHR_portability_subset");
		if (!Input.bFillModeNonSolid)
			Result.RejectionReasons.emplace_back("missing required fillModeNonSolid feature");
		if (!Input.bIndependentBlend)
			Result.RejectionReasons.emplace_back("missing required independentBlend feature");
		// Direct/compute work remains executable without shader-visible base-instance
		// parameters. Indirect graphics capability is conservatively gated separately.
		Result.bEnableShaderDrawParameters = Input.bShaderDrawParameters;
		if (Input.MaxImageDimension2D == 0)
			Result.RejectionReasons.emplace_back("maxImageDimension2D is zero");
		if (Input.MaxImageDimensionCube == 0)
			Result.RejectionReasons.emplace_back("maxImageDimensionCube is zero");
		if (Input.MaxImageArrayLayers < TextureCubeFaceCount)
			Result.RejectionReasons.push_back(std::format("maxImageArrayLayers is below six actual={} required={}", Input.MaxImageArrayLayers, TextureCubeFaceCount));
		if (std::ranges::any_of(Input.MaxComputeWorkGroupCount,
			[](uint32 Limit) { return Limit == 0; }))
			Result.RejectionReasons.emplace_back("maxComputeWorkGroupCount contains a zero limit");
		for (uint32 Index = 0; Index < Input.QueueFamilies.size(); ++Index)
		{
			const FVulkanQueueFamilyCandidate& Queue = Input.QueueFamilies[Index];
			const vk::QueueFlags Required = vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute;
			if (Queue.QueueCount > 0 && (Queue.Flags & Required) == Required
				&& (!Input.bRequirePresentation || Queue.bSupportsPlatformPresentation))
			{
				Result.GraphicsPresentQueueFamilyIndex = static_cast<int32>(Index);
				break;
			}
		}
		if (Result.GraphicsPresentQueueFamilyIndex < 0)
			Result.RejectionReasons.emplace_back(Input.bRequirePresentation
				? "no queue family provides graphics, compute, and platform presentation"
				: "no queue family provides graphics and compute");
		if (!Result.IsSuitable()) return Result;
		Result.ComputeQueueFamilyIndex = Result.GraphicsPresentQueueFamilyIndex;
		Result.bEnableTimelineSemaphores = Input.bTimelineSemaphoreFeature
			&& (Input.ApiVersion >= VK_API_VERSION_1_2
				|| HasExtension(Input.AvailableExtensions, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME));
		// MoltenVK can signal a Metal event before its command-buffer completion
		// handler runs. Native destruction needs the handler-backed fence too.
		Result.bFenceEndOfPipe = Result.bEnableTimelineSemaphores && Input.DriverId == vk::DriverId::eMoltenvk;
		if (Result.bEnableTimelineSemaphores && Input.ApiVersion < VK_API_VERSION_1_2)
			Result.EnabledExtensions.emplace_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
		if (Result.bEnableTimelineSemaphores && Input.ComputeQueuePolicy != EVulkanComputeQueuePolicy::Disabled)
		{
			if (Input.ComputeQueuePolicy != EVulkanComputeQueuePolicy::SameFamily)
				for (uint32 Index = 0; Index < Input.QueueFamilies.size(); ++Index)
				{
					const auto& Queue = Input.QueueFamilies[Index];
					if (Queue.QueueCount && (Queue.Flags & vk::QueueFlagBits::eCompute)
						&& !(Queue.Flags & vk::QueueFlagBits::eGraphics))
					{
						Result.ComputeQueueFamilyIndex = static_cast<int32>(Index);
						break;
					}
				}
			if (Result.ComputeQueueFamilyIndex == Result.GraphicsPresentQueueFamilyIndex
				&& Input.ComputeQueuePolicy != EVulkanComputeQueuePolicy::DedicatedFamily
				&& Input.QueueFamilies[Result.GraphicsPresentQueueFamilyIndex].QueueCount > 1)
				Result.ComputeQueueIndex = 1;
		}

		Result.EnabledExtensions.emplace_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
		// Timestamp writes share a device clock across submissions only with this extension.
		for (const auto* Extension : {VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME})
		{
			if (!HasExtension(Input.AvailableExtensions, Extension)) continue;
			Result.EnabledExtensions.emplace_back(Extension);
			Result.bEnableCalibratedTimestamps = true;
			break;
		}
		if (Input.bRequirePortabilitySubset)
			Result.EnabledExtensions.emplace_back(PortabilitySubsetExtension);
		const bool bSynchronization2Extension = HasExtension(
			Input.AvailableExtensions, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		Result.bEnableSynchronization2 = Input.bSynchronization2Feature
			&& (Input.ApiVersion >= VK_API_VERSION_1_3 || bSynchronization2Extension);
		Result.bEnableEvents = !Input.bRequirePortabilitySubset || Input.bEventsFeature;
		if (Result.bEnableSynchronization2 && Input.ApiVersion < VK_API_VERSION_1_3)
			Result.EnabledExtensions.emplace_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		Result.bEnableSwapchainMaintenance1 = Input.bHasSwapchainMaintenanceInstanceDependencies
			&& Input.bSwapchainMaintenanceFeature
			&& HasExtension(Input.AvailableExtensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
		if (Result.bEnableSwapchainMaintenance1)
			Result.EnabledExtensions.emplace_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
		return Result;
	}

	auto IsVulkanPhysicalDeviceCandidatePreferred(
		const FVulkanPhysicalDeviceCandidateInput& Left,
		const FVulkanPhysicalDeviceCandidateInput& Right) -> bool
	{
		return std::tuple{
			DeviceTypePreference(Left.DeviceType),
			std::numeric_limits<uint32>::max() - Left.MaxImageDimension2D,
			std::numeric_limits<uint32>::max() - Left.ApiVersion,
			Left.VendorId, Left.DeviceId, Left.DeviceName}
			< std::tuple{
				DeviceTypePreference(Right.DeviceType),
				std::numeric_limits<uint32>::max() - Right.MaxImageDimension2D,
				std::numeric_limits<uint32>::max() - Right.ApiVersion,
				Right.VendorId, Right.DeviceId, Right.DeviceName};
	}

	FDeferredDeletionQueue::FDeferredDeletionQueue(FVulkanDevice* InDevice)
		: Device(InDevice)
	{
	}

	auto FDeferredDeletionQueue::ReleaseResources(bool bDeleteImmediately) -> void
	{
		CheckRHIExecutionThread();
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.ProcessDeleteQueue");
		if (bDeleteImmediately)
		{
			for (auto& Batch : Quarantine) ReleaseBatch(Batch);
			Quarantine.clear();
		}
		FDeletionBatch Batch;
		{
			std::lock_guard Lock(Mutex);
			if (Incoming.Entries.empty()) return;
			std::swap(Batch, Incoming);
		}
		if (bDeleteImmediately)
		{
			ReleaseBatch(Batch);
			return;
		}
		Device->GetSubmissionCoordinator().EnqueueEndOfPipeTask([this, Batch = std::move(Batch)](bool Completed) mutable {
			if (!Completed || !Quarantine.empty() || std::ranges::any_of(Device->GetPhysicalQueues(), &FVulkanQueue::HasFailed))
				Quarantine.push_back(std::move(Batch));
			else ReleaseBatch(Batch);
		});
	}

	void FDeferredDeletionQueue::ReleaseBatch(FDeletionBatch& Batch)
	{
		const auto* Graphics = Device->GetGraphicsQueue();
		const uint64 Watermark = Graphics ? Graphics->GetCompletedTimelineSemaphoreValue() : 0;
		const uint64 MaxTokenLag = Watermark - std::min(Batch.MinGraphicsToken, Watermark);
		ReleaseResourceImmediately(Batch.Entries);
		GVulkanMemoryBaselineTracker.RecordDeferredDeletesReleased(Batch.Entries.size(), MaxTokenLag);
	}

	auto FDeferredDeletionQueue::Clear() -> void
	{
		ReleaseResources(true);
	}

	void FDeferredDeletionQueue::PinPipeline(VkPipeline Pipeline)
	{
		std::lock_guard Lock(Mutex);
		auto& Use = RecordedPipelines[Pipeline];
		check(!Use.bDeletePending);
		++Use.Count;
	}

	void FDeferredDeletionQueue::UnpinPipeline(VkPipeline Pipeline)
	{
		{
			std::lock_guard Lock(Mutex);
			auto It = RecordedPipelines.find(Pipeline);
			check(It != RecordedPipelines.end() && It->second.Count);
			if (--It->second.Count) return;
			const bool Pending = It->second.bDeletePending;
			RecordedPipelines.erase(It);
			if (!Pending) return;
		}
		// Graphics eviction or object destruction detached the handle before
		// requesting deletion. No new recording can acquire it now.
		EnqueueResource(EType::Pipeline, vk::Pipeline(Pipeline));
	}

	void FDeferredDeletionQueue::Enqueue(EType Type, uint64 Handle, const FVulkanAllocation& Allocation)
	{
		const auto* Queue = Device->GetGraphicsQueue();
		const uint64 Token = Queue ? Queue->GetLastSubmittedTimelineSemaphoreValue() : 0;
		std::lock_guard Lock(Mutex);
		if (Type == EType::Pipeline)
		{
			if (auto It = RecordedPipelines.find(reinterpret_cast<VkPipeline>(Handle)); It != RecordedPipelines.end())
			{
				check(!It->second.bDeletePending);
				It->second.bDeletePending = true;
				return;
			}
		}
		Incoming.Entries.push_back({Type, Handle, Allocation});
		Incoming.MinGraphicsToken = std::min(Incoming.MinGraphicsToken, Token);
		GVulkanMemoryBaselineTracker.RecordDeferredDeleteEnqueued();
	}

#define DURIN_VK_DESTROY_CASE(Type, ...)                                                 \
	case EType::Type:                                                                   \
		__VA_ARGS__                                                                     \
		DeviceHandle.destroy##Type(vk::Type{reinterpret_cast<Vk##Type>(Entry.Handle)}); \
		break

#define DURIN_VMA_DESTROY_CASE(Type, ...)                                                                   \
	case EType::Type:                                                                                      \
		__VA_ARGS__                                                                                        \
		MemoryManager.Destroy##Type(Entry.Allocation, vk::Type{reinterpret_cast<Vk##Type>(Entry.Handle)}); \
		break

	auto FDeferredDeletionQueue::ReleaseResourceImmediately(std::vector<FEntry>& InEntries) const -> void
	{
		const vk::Device DeviceHandle = Device->GetHandle();
		FVulkanMemoryManager& MemoryManager = Device->GetMemoryManager();

		for (FEntry& Entry : InEntries)
		{
			if (Entry.Allocation.IsValid())
			{
				switch (Entry.Type)
				{
					DURIN_VMA_DESTROY_CASE(Image);
					DURIN_VMA_DESTROY_CASE(Buffer);
				default:
					DURIN_ERROR("Failed to release a deferred Vulkan allocation: unsupported resourceType={}.", static_cast<uint32>(Entry.Type));
					break;
				}
			}
			else
			{
				switch (Entry.Type)
				{
					DURIN_VK_DESTROY_CASE(RenderPass);
					DURIN_VK_DESTROY_CASE(Buffer);
					DURIN_VK_DESTROY_CASE(BufferView);
					DURIN_VK_DESTROY_CASE(Image);
					DURIN_VK_DESTROY_CASE(ImageView);
					DURIN_VK_DESTROY_CASE(Pipeline);
					DURIN_VK_DESTROY_CASE(PipelineLayout);
					DURIN_VK_DESTROY_CASE(DescriptorPool);
					DURIN_VK_DESTROY_CASE(Framebuffer);
					DURIN_VK_DESTROY_CASE(DescriptorSetLayout);
					DURIN_VK_DESTROY_CASE(Sampler);
					DURIN_VK_DESTROY_CASE(Semaphore);
					DURIN_VK_DESTROY_CASE(ShaderModule);
					DURIN_VK_DESTROY_CASE(Event);
					// TODO: Others
				default:
					DURIN_ERROR("Failed to release a deferred Vulkan resource: unsupported resourceType={}.", static_cast<uint32>(Entry.Type));
					break;
				}
			}
		}
	}

	FVulkanDevice::FVulkanDevice(
		FVulkanDynamicRHI* InRHI,
		vk::PhysicalDevice InGpu,
		FVulkanPhysicalDeviceCandidateEvaluation InEvaluation)
		: RHI(InRHI)
		, Gpu(InGpu)
		, FenceManager({*this})
		, DeferredDeletionQueue(this)
	{
		check(InEvaluation.IsSuitable());
		GraphicsQueueFamilyIndex = InEvaluation.GraphicsPresentQueueFamilyIndex;
		ComputeQueueFamilyIndex = InEvaluation.ComputeQueueFamilyIndex;
		ComputeQueueIndex = InEvaluation.ComputeQueueIndex;
		bSupportsCalibratedTimestamps = InEvaluation.bEnableCalibratedTimestamps;
		bSupportsTimelineSemaphores = InEvaluation.bEnableTimelineSemaphores;
		bFenceEndOfPipe = InEvaluation.bFenceEndOfPipe;
		DeviceExtensions = std::move(InEvaluation.EnabledExtensions);
		bSupportsSwapchainMaintenance1 = InEvaluation.bEnableSwapchainMaintenance1;
		bSupportsShaderDrawParameters = InEvaluation.bEnableShaderDrawParameters;
		bSupportsSynchronization2 = InEvaluation.bEnableSynchronization2;
		bSupportsEvents = InEvaluation.bEnableEvents;
	}

	FVulkanDevice::~FVulkanDevice()
	{
		Destroy();
	}

	void FVulkanDevice::InitGpu(const uint32 EnabledInstanceExtensionCount)
	{
		CheckRHIExecutionThread();
		GpuProps = Gpu.getProperties();
		DURIN_TRACE("Vulkan physical device: name=\"{}\", type={}, vendor=0x{:04x}, device=0x{:04x}, API={}.{}.{}, driver=0x{:x}.",
			GpuProps.deviceName.data(), vk::to_string(GpuProps.deviceType), GpuProps.vendorID, GpuProps.deviceID,
			vk::apiVersionMajor(GpuProps.apiVersion), vk::apiVersionMinor(GpuProps.apiVersion), vk::apiVersionPatch(GpuProps.apiVersion), GpuProps.driverVersion);

		QueueFamilyProps = Gpu.getQueueFamilyProperties();
		CreateDevice();
		DURIN_INFO("Device initialized: GPU=\"{}\" | Vulkan {}.{}.{}",
			GpuProps.deviceName.data(), vk::apiVersionMajor(GpuProps.apiVersion),
			vk::apiVersionMinor(GpuProps.apiVersion), vk::apiVersionPatch(GpuProps.apiVersion));
		DURIN_TRACE("Vulkan enabled extensions: instance={}, device={}.",
			EnabledInstanceExtensionCount, DeviceExtensions.size());
		MemoryManager.Init(this);
#if !DURIN_BUILD_SHIPPING
		if (const char* Policy = std::getenv("DURIN_VULKAN_BATCH_TRANSITIONS"))
			bBatchTransitions = std::string_view(Policy) != "off";
		if (const char* Policy = std::getenv("DURIN_VULKAN_MINIMAL_SUBMITS"))
			bMinimalSubmits = std::string_view(Policy) != "off";
#endif
		const char* SplitPolicy = std::getenv("DURIN_VULKAN_SPLIT_BARRIERS");
		QueueCapabilities.bSplitBarriers = bSupportsSynchronization2 && bSupportsEvents && SplitPolicy
			&& std::string_view(SplitPolicy) == "1";
		QueueCapabilities.bExecutionTransitions = true;
		const auto& GraphicsProperties = QueueFamilyProps[GraphicsQueueFamilyIndex];
		QueueCapabilities.Queues.push_back({.Id = {0},
			.OwnershipDomain = static_cast<uint32>(GraphicsQueueFamilyIndex),
			.bGraphics = true,
			.bCompute = bool(GraphicsProperties.queueFlags & vk::QueueFlagBits::eCompute),
			.bCopy = true, .bTimestamps = GraphicsProperties.timestampValidBits != 0});
		if (ComputeQueue)
		{
			const auto& Properties = QueueFamilyProps[ComputeQueueFamilyIndex];
			QueueCapabilities.Compute = ComputeQueue->GetId();
			QueueCapabilities.Queues.push_back({.Id = ComputeQueue->GetId(),
				.OwnershipDomain = static_cast<uint32>(ComputeQueueFamilyIndex),
				.bGraphics = bool(Properties.queueFlags & vk::QueueFlagBits::eGraphics),
				.bCompute = true, .bCopy = true, .bTimestamps = Properties.timestampValidBits != 0});
			QueueCapabilities.bIndependentCompute = true;
			QueueCapabilities.bResourceHandoffs = true;
		}
		GPUTimingManager = new FVulkanGPUTimingManager(*this);
		UploadArena = new FVulkanTransferArena(*this, {
			.AllocationClass = EVulkanAllocationClassCandidate::TransferUpload,
			.PageSize = 8ull * 1024 * 1024,
			.MaxPageCount = 4,
			.DebugName = "VulkanUploadArena",
			.MaxCachedUploadBytes = 96ull * 1024 * 1024});
		ReadbackArena = new FVulkanTransferArena(*this, {
			.AllocationClass = EVulkanAllocationClassCandidate::TransferReadback,
			.PageSize = 4ull * 1024 * 1024,
			.MaxPageCount = 2,
			.DebugName = "VulkanReadbackArena"});

		UniformBufferPool = new FVulkanUniformBufferPool(*this);
		DynamicBufferPool = new FVulkanDynamicBufferPool(*this);
		ImmediateContext = new FVulkanCommandListContext(RHI, *this, GraphicsQueue);
		SubmissionCoordinator = std::make_unique<FVulkanSubmissionCoordinator>(*this);
		if (ComputeQueue)
			ComputeContext = new FVulkanCommandListContext(RHI, *this, ComputeQueue);

		RenderPassManager = new FVulkanRenderPassManager(*this);
		PipelineStateCache = new FVulkanPipelineStateCacheManager(*this);
		DescriptorSetCache = new FVulkanDescriptorSetLayoutCache(*this);
		DescriptorPoolsManager = new FVulkanDescriptorPoolsManager();
		PipelineCacheStatistics.GraphicsPipelines.Capacity = 2048;

		for (auto& Frame : Frames)
		{
			Frame = new FVulkanFrame(*this);
		}
		const char* SubmitMode = std::getenv("DURIN_VULKAN_SUBMISSION_THREAD");
		if (IsInRHIThread() && SupportsTimelineSemaphores() && (!SubmitMode || std::string_view(SubmitMode) != "off"))
			SubmissionCoordinator->StartThread();
		const char* Mode = std::getenv("DURIN_VULKAN_INTERRUPT_THREAD");
		if (IsInRHIThread() && SupportsTimelineSemaphores() && (!Mode || std::string_view(Mode) != "off"))
		{
			InterruptThread = std::make_unique<FVulkanInterruptThread>(*this);
			if (!InterruptThread->Start()) InterruptThread.reset();
		}
	}

	auto FVulkanDevice::ResetPipelineCacheStatistics() -> void
	{
		std::lock_guard Lock(PipelineCacheStatisticsMutex);
		const uint64 DescriptorOccupancy = PipelineCacheStatistics.DescriptorSnapshots.Occupancy;
		const uint64 DescriptorValueOccupancy = PipelineCacheStatistics.DescriptorValueOccupancy;
		const uint64 LayoutOccupancy = PipelineCacheStatistics.StructuralLayouts.Occupancy;
		const uint64 PipelineOccupancy = PipelineCacheStatistics.GraphicsPipelines.Occupancy;
		const uint64 ComputePipelineOccupancy =
			PipelineCacheStatistics.ComputePipelines.Occupancy;
		PipelineCacheStatistics = {};
		ComputeSetCount.store(0, std::memory_order_relaxed);
		GraphicsSetHits.store(0, std::memory_order_relaxed);
		PipelineCacheStatistics.DescriptorSnapshots.Occupancy = DescriptorOccupancy;
		PipelineCacheStatistics.DescriptorValueOccupancy = DescriptorValueOccupancy;
		PipelineCacheStatistics.StructuralLayouts.Occupancy = LayoutOccupancy;
		PipelineCacheStatistics.GraphicsPipelines.Capacity = 2048;
		PipelineCacheStatistics.GraphicsPipelines.Occupancy = PipelineOccupancy;
		PipelineCacheStatistics.ComputePipelines.Occupancy =
			ComputePipelineOccupancy;
	}

	auto FVulkanDevice::CreateDevice() -> void
	{
		assert(Device == VK_NULL_HANDLE);
		const std::array<float, 2> QueuePriorities{1.0f, 1.0f};
		std::vector<vk::DeviceQueueCreateInfo> QueueCreateInfos;
		QueueCreateInfos.emplace_back(vk::DeviceQueueCreateFlags{}, GraphicsQueueFamilyIndex,
			ComputeQueueFamilyIndex == GraphicsQueueFamilyIndex ? ComputeQueueIndex + 1 : 1, QueuePriorities.data());
		if (ComputeQueueFamilyIndex != GraphicsQueueFamilyIndex)
			QueueCreateInfos.emplace_back(vk::DeviceQueueCreateFlags{}, ComputeQueueFamilyIndex, 1, QueuePriorities.data());

		vk::PhysicalDeviceFeatures DeviceFeatures;
		const vk::PhysicalDeviceFeatures AvailableFeatures = Gpu.getFeatures();
		DeviceFeatures.imageCubeArray = AvailableFeatures.imageCubeArray;
		DeviceFeatures.fillModeNonSolid = AvailableFeatures.fillModeNonSolid;
		DeviceFeatures.independentBlend = AvailableFeatures.independentBlend;
		DeviceFeatures.depthClamp = AvailableFeatures.depthClamp;
		DeviceFeatures.depthBiasClamp = AvailableFeatures.depthBiasClamp;
		DeviceFeatures.wideLines = AvailableFeatures.wideLines;
		// Fragment storage-image writes require explicit logical-device enablement.
		DeviceFeatures.fragmentStoresAndAtomics = AvailableFeatures.fragmentStoresAndAtomics;
		vk::DeviceCreateInfo DeviceInfo;
		vk::PhysicalDeviceVulkan11Features Vulkan11Features;
		vk::PhysicalDeviceVulkan13Features Vulkan13Features;
		vk::PhysicalDeviceSynchronization2FeaturesKHR Synchronization2Features;
		vk::PhysicalDeviceSwapchainMaintenance1FeaturesEXT SwapchainMaintenanceFeatures;
		vk::PhysicalDeviceTimelineSemaphoreFeatures TimelineFeatures;
		std::vector<const char*> DeviceExtensionNames;
		for (const std::string& Extension : DeviceExtensions)
			DeviceExtensionNames.push_back(Extension.c_str());
		DeviceInfo.setQueueCreateInfos(QueueCreateInfos);
		DeviceInfo.setPEnabledFeatures(&DeviceFeatures);
		DeviceInfo.setEnabledExtensionCount(static_cast<uint32>(DeviceExtensionNames.size()));
		DeviceInfo.setPpEnabledExtensionNames(DeviceExtensionNames.data());
		Vulkan11Features.shaderDrawParameters = bSupportsShaderDrawParameters ? vk::True : vk::False;
		DeviceInfo.setPNext(&Vulkan11Features);
		void* FeatureTail = &Vulkan11Features;
		if (bSupportsSynchronization2)
		{
			if (GpuProps.apiVersion >= VK_API_VERSION_1_3)
			{
				Vulkan13Features.synchronization2 = vk::True;
				Vulkan11Features.setPNext(&Vulkan13Features);
				FeatureTail = &Vulkan13Features;
			}
			else
			{
				Synchronization2Features.synchronization2 = vk::True;
				Vulkan11Features.setPNext(&Synchronization2Features);
				FeatureTail = &Synchronization2Features;
			}
		}
		if (bSupportsSwapchainMaintenance1)
		{
			SwapchainMaintenanceFeatures.swapchainMaintenance1 = vk::True;
			if (FeatureTail == &Vulkan13Features) Vulkan13Features.setPNext(&SwapchainMaintenanceFeatures);
			else if (FeatureTail == &Synchronization2Features) Synchronization2Features.setPNext(&SwapchainMaintenanceFeatures);
			else Vulkan11Features.setPNext(&SwapchainMaintenanceFeatures);
		}
		if (bSupportsTimelineSemaphores)
		{
			TimelineFeatures.timelineSemaphore = vk::True;
			TimelineFeatures.setPNext(&Vulkan11Features);
			DeviceInfo.setPNext(&TimelineFeatures);
		}

		Device = Gpu.createDevice(DeviceInfo);
		RHI->GetDebugUtils().InitializeDevice(Device);
		RHI->GetDebugUtils().NameObject(Device, "Durin.LogicalDevice");
		RHI->GetDebugUtils().NameObject(Gpu, "Durin.PhysicalDevice");

		PhysicalQueues.reserve(2);
		GraphicsQueue = new FVulkanQueue(this, GraphicsQueueFamilyIndex, 0, {0});
		PhysicalQueues.push_back(GraphicsQueue);
		RHI->GetDebugUtils().NameObject(
			GraphicsQueue->GetHandle(), "Durin.Queue.GraphicsPresent");
		if (ComputeQueueFamilyIndex != GraphicsQueueFamilyIndex || ComputeQueueIndex != 0)
		{
			ComputeQueue = new FVulkanQueue(this, ComputeQueueFamilyIndex, ComputeQueueIndex, {1});
			PhysicalQueues.push_back(ComputeQueue);
			RHI->GetDebugUtils().NameObject(ComputeQueue->GetHandle(), "Durin.Queue.Compute");
		}
		DURIN_TRACE("Vulkan queue selection: graphics=({},0), compute=({},{}), timeline={}, endOfPipeFence={}; transfer and presentation use graphics.",
			GraphicsQueueFamilyIndex, ComputeQueueFamilyIndex, ComputeQueueIndex, bSupportsTimelineSemaphores, bFenceEndOfPipe);
	}

	auto FVulkanDevice::ValidatePresentSupport(vk::SurfaceKHR InSurface) const -> bool
	{
		if (!Gpu.getSurfaceSupportKHR(GraphicsQueueFamilyIndex, InSurface))
		{
			DURIN_ERROR("Vulkan surface is incompatible with the provisioned graphics/presentation queue family {}.",
				GraphicsQueueFamilyIndex);
			return false;
		}
		return true;
	}

	void FVulkanDevice::SetSubmissionObserver(IVulkanSubmissionObserver* InObserver)
	{
		CheckRHIExecutionThread();
		SubmissionCoordinator->DrainSubmissions();
		require(!SubmissionObserver || !InObserver);
		SubmissionObserver = InObserver;
	}

	auto FVulkanDevice::WaitUntilIdle() const -> void
	{
		CheckRHIExecutionThread();
		auto* Observer = GetSubmissionObserver();
		using FClock = IVulkanSubmissionObserver::FClock;
		const auto Begin = Observer ? FClock::now() : FClock::time_point{};
		for (auto* Queue : PhysicalQueues) Queue->WaitForAll();
		if (Observer) Observer->OnWait(IVulkanSubmissionObserver::EWait::DeviceIdle, Begin, FClock::now());
		if (SubmissionCoordinator && std::ranges::none_of(PhysicalQueues, &FVulkanQueue::HasFailed))
			SubmissionCoordinator->WaitForEndOfPipe();
	}

	vk::Device FVulkanDevice::GetHandle() const
	{
		return Device;
	}

	vk::PhysicalDevice FVulkanDevice::GetGpu() const
	{
		return Gpu;
	}

	auto FVulkanDevice::GetRenderPassManager() const -> FVulkanRenderPassManager&
	{
		check(RenderPassManager);
		// ReSharper disable once CppDFANullDereference
		return *RenderPassManager;
	}

	auto FVulkanDevice::GetCurrentFrame() -> FVulkanFrame&
	{
		CheckRHIExecutionThread();
		return *Frames[CurrentFrameIndex];
	}

	auto FVulkanDevice::SetCurrentFrameIndex(uint32 FrameIndex) -> void
	{
		CheckRHIExecutionThread();
		check(FrameIndex < Frames.size());
		CurrentFrameIndex = FrameIndex;
	}

	auto FVulkanDevice::NotifyDeleted_Image(vk::Image Image) -> void
	{
		GetRenderPassManager().NotifyDeleted_Image(Image);
	}

	auto FVulkanDevice::NotifyDeleted_GraphicsPipeline(
		FVulkanGraphicsPipelineState* PipelineState) -> void
	{
		CheckRHIExecutionThread();
		if (ImmediateContext)
		{
			ImmediateContext->NotifyDeleted_GraphicsPipeline(PipelineState);
		}
		if (ComputeContext && ComputeContext != ImmediateContext)
			ComputeContext->NotifyDeleted_GraphicsPipeline(PipelineState);
	}

	auto FVulkanDevice::NotifyDeleted_ComputePipeline(
		FVulkanComputePipelineState* PipelineState) -> void
	{
		CheckRHIExecutionThread();
		if (PipelineStateCache) PipelineStateCache->NotifyDeletedComputePipeline(PipelineState);
		if (ImmediateContext)
			ImmediateContext->NotifyDeleted_ComputePipeline(PipelineState);
		if (ComputeContext && ComputeContext != ImmediateContext)
			ComputeContext->NotifyDeleted_ComputePipeline(PipelineState);
	}

	auto FVulkanDevice::GetImmediateContext() const -> FVulkanCommandListContext*
	{
		return ImmediateContext;
	}

	auto FVulkanDevice::GetQueueContext(FRHIQueueId Id) const -> FVulkanCommandListContext*
	{
		if (GraphicsQueue && GraphicsQueue->GetId() == Id) return ImmediateContext;
		if (ComputeQueue && ComputeQueue->GetId() == Id) return ComputeContext;
		return nullptr;
	}

	auto FVulkanDevice::FindQueue(FRHIQueueId Id) const -> FVulkanQueue*
	{
		for (auto* Queue : PhysicalQueues)
			if (Queue->GetId() == Id) return Queue;
		return nullptr;
	}

	void FVulkanDevice::KickInterruptThread()
	{
		if (InterruptThread) InterruptThread->Kick();
	}

	auto FVulkanDevice::PollQueues() const -> void
	{
		CheckRHIExecutionThread();
		if (!InterruptThread)
			for (auto* Queue : PhysicalQueues) Queue->ProcessInterruptQueue();
		if (SubmissionCoordinator) SubmissionCoordinator->PollInlineEndOfPipe();
	}

	auto FVulkanDevice::WaitForUses(const FRHIRetirementPrerequisites& Uses) const -> void
	{
		CheckRHIExecutionThread();
		for (const auto& SyncPoint : Uses.GetSyncPoints())
		{
			if (SyncPoint.GetState() == ERHIGPUSubmissionState::Canceled) continue;
			auto* Queue = FindQueue(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
			require(Queue && Queue->WaitForSyncPoint(SyncPoint, UINT64_MAX)
				== ERHIGPUWaitResult::Complete);
		}
		require(Uses.IsRetirementEligible());
	}

	auto FVulkanDevice::Destroy() -> void
	{
		CheckRHIExecutionThread();
		if (!Device)
		{
			return;
		}
		try
		{
			// Teardown also covers WSI operations and quarantined native work.
			if (SubmissionCoordinator) SubmissionCoordinator->StopThread();
			Device.waitIdle();
			WaitUntilIdle();
		}
		catch (const vk::SystemError& Error)
		{
			if (Error.code().value() != static_cast<int>(vk::Result::eErrorDeviceLost)) throw;
			for (auto* Queue : PhysicalQueues) Queue->FailSubmission(true);
		}
		InterruptThread.reset();
		// Sealed recordings still refer to context command pools. Detach them before
		// terminal timeline teardown and before destroying those pools.
		if (SubmissionCoordinator) SubmissionCoordinator->DiscardPending();
		for (auto* Queue : PhysicalQueues) Queue->ReleaseAfterDeviceStopped();
		if (SubmissionCoordinator) SubmissionCoordinator->WaitForEndOfPipe();

		delete ImmediateContext;
		ImmediateContext = nullptr;
		delete ComputeContext;
		ComputeContext = nullptr;

		for (auto*& Frame : Frames)
		{
			delete Frame;
			Frame = nullptr;
		}
		delete ReadbackArena;
		delete UniformBufferPool;
		delete DynamicBufferPool;
		DynamicBufferPool = nullptr;
		UniformBufferPool = nullptr;
		ReadbackArena = nullptr;
		delete UploadArena;
		UploadArena = nullptr;
		delete DescriptorPoolsManager;
		DescriptorPoolsManager = nullptr;

		delete PipelineStateCache;
		PipelineStateCache = nullptr;

		if (RenderPassManager)
		{
			RenderPassManager->ReleaseFramebuffers();
		}
		RHIFlushDeferredResources();
		delete DescriptorSetCache;
		DescriptorSetCache = nullptr;
		delete GPUTimingManager;
		GPUTimingManager = nullptr;
		delete RenderPassManager;
		RenderPassManager = nullptr;
		DeferredDeletionQueue.Clear();
		MemoryManager.Deinit();

		for (auto* Queue : PhysicalQueues) delete Queue;
		PhysicalQueues.clear();
		GraphicsQueue = nullptr;
		ComputeQueue = nullptr;
		FenceManager.Deinit();

		DeferredDeletionQueue.ReleaseResources(true);

		Device.destroy();
		Device = nullptr;
	}
} // namespace Durin::VulkanRHI
