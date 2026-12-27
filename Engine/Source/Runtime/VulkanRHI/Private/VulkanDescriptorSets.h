#pragma once

#include "CoreMinimal.h"
#include "Hash/XxHash.h"
#include "VulkanRHIAPI.h"

#include "VulkanPlatform.h"
#include "Tasks/Task.h"

#include "RHIResources.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanLayout;

	// Accumulates descriptor counts required to allocate a compatible Vulkan pool.
	struct FVulkanDescriptorRequirements
	{
		uint32 MaxSets = 0;
		// All currently supported descriptor types are core Vulkan types.
		std::array<uint32, static_cast<size_t>(vk::DescriptorType::eInputAttachment) + 1> Counts{};
		auto operator[](vk::DescriptorType Type) -> uint32&
		{
			const auto Index = static_cast<size_t>(Type);
			require(Index < Counts.size());
			return Counts[Index];
		}
		bool operator==(const FVulkanDescriptorRequirements&) const = default;
		struct FHasher
		{
			size_t operator()(const FVulkanDescriptorRequirements& Key) const
			{
				return FXxHash64::HashBuffer(Key.Counts.data(), sizeof(Key.Counts)).HashValue ^ Key.MaxSets;
			}
		};

		auto ScaleToSetCapacity(uint32 TargetSetCapacity) const
			-> FVulkanDescriptorRequirements
		{
			check(MaxSets > 0);
			const uint64 AllocationCapacity =
				(std::max(TargetSetCapacity, MaxSets) + static_cast<uint64>(MaxSets) - 1)
				/ MaxSets;
			const uint64 ScaledSetCapacity = AllocationCapacity * MaxSets;
			checkf(ScaledSetCapacity <= std::numeric_limits<uint32>::max(),
				"Vulkan descriptor pool set capacity overflow: requestedSets={}, targetSets={}",
				MaxSets, TargetSetCapacity);

			FVulkanDescriptorRequirements Result;
			Result.MaxSets = static_cast<uint32>(ScaledSetCapacity);
			for (size_t Index = 0; Index < Counts.size(); ++Index)
			{
				const uint32 Count = Counts[Index];
				const uint64 ScaledCount = AllocationCapacity * Count;
				checkf(ScaledCount <= std::numeric_limits<uint32>::max(),
					"Vulkan descriptor pool type capacity overflow: type={}, requestedDescriptors={}, allocations={}",
					Index, Count, AllocationCapacity);
				Result.Counts[Index] = static_cast<uint32>(ScaledCount);
			}
			return Result;
		}

		auto Add(const FVulkanDescriptorRequirements& Other) -> void
		{
			MaxSets += Other.MaxSets;
			for (size_t Index = 0; Index < Counts.size(); ++Index) Counts[Index] += Other.Counts[Index];
		}
	};

	// Registered once per layout. IDs are local to the backend and never serialized.
	class FVulkanDescriptorPoolUsage
	{
	public:
		FVulkanDescriptorPoolUsage() = default;
		VULKANRHI_API explicit FVulkanDescriptorPoolUsage(const FVulkanDescriptorRequirements& InRequirements);
		uint32 GetTypesUsageID() const { return TypesUsageID; }
		const FVulkanDescriptorRequirements& GetRequirements() const { return Requirements; }
	private:
		FVulkanDescriptorRequirements Requirements;
		uint32 TypesUsageID = 0;
	};

	constexpr uint32 DescriptorPoolAllocations(size_t Index)
	{
		return 32u << std::min<size_t>(Index, 2);
	}

	// Describes the array of descriptor set layouts which will be used to create pipeline layouts.
	// Only describe the information, does not hold any runtime object
	class FVulkanDescriptorSetsLayoutInfo
	{
	public:
		FVulkanDescriptorSetsLayoutInfo(FVulkanDevice& Device, const FRHIShader* First, const FRHIShader* Second);

		struct FBinding
		{
			uint32 Slot;
			uint32 ArraySize;
			ERHIBindingType Type;
			vk::DescriptorType DescriptorType;
			EShaderStageFlags Stages;
			auto operator==(const FBinding&) const -> bool = default;
		};

		// Structural key for one set index.
		struct FSetLayout
		{
			std::vector<FBinding> LayoutBindings;
			FXxHash64 Hash;

			auto GenerateHash() -> void
			{
				FXxHash64Builder Builder;
				for (const auto& Binding : LayoutBindings)
				{
					Builder.UpdateValue(Binding.Slot);
					Builder.UpdateValue(Binding.ArraySize);
					Builder.UpdateValue(Binding.Type);
					Builder.UpdateValue(Binding.DescriptorType);
					Builder.UpdateValue(Binding.Stages);
				}
				Hash = Builder.Finalize();
			}

			auto operator==(const FSetLayout& Other) const -> bool
			{
				return Hash == Other.Hash && LayoutBindings == Other.LayoutBindings;
			}
		};

		// Hashes one descriptor-set layout for structural cache lookup.
		struct FSetLayoutHasher
		{
			auto operator()(const FSetLayout& Layout) const -> size_t
			{
				return Layout.Hash.HashValue;
			}
		};

		struct FHasher
		{
			auto operator()(const FVulkanDescriptorSetsLayoutInfo& Info) const -> size_t
			{
				FXxHash64Builder Builder;
				for (const auto& Set : Info.SetLayouts) Builder.UpdateValue(Set.Hash.HashValue);
				return Builder.Finalize().HashValue;
			}
		};
		auto operator==(const FVulkanDescriptorSetsLayoutInfo& Other) const -> bool { return SetLayouts == Other.SetLayouts; }
		auto GetLayouts() const -> const std::vector<FSetLayout>& { return SetLayouts; }
	private:
		std::vector<FSetLayout> SetLayouts;
	};

	// Owns one cached Vulkan descriptor-set layout and its allocation requirements.
	struct FVulkanDescriptorSetLayoutEntry
	{
		// The Vulkan descriptor set layout handle
		vk::DescriptorSetLayout Handle{};
		std::shared_ptr<void> MetadataReservation;
	};

	// Reuses Vulkan descriptor-set layouts with identical structural descriptions.
	class FVulkanDescriptorSetLayoutCache
	{
	public:
		explicit FVulkanDescriptorSetLayoutCache(FVulkanDevice& InDevice) : Device(InDevice) {}

		~FVulkanDescriptorSetLayoutCache();

		auto GetOrCreateDescriptorSetLayout(const FVulkanDescriptorSetsLayoutInfo::FSetLayout& Layout) -> vk::DescriptorSetLayout;

	private:
		using FVulkanDescriptorSetLayoutMap = std::unordered_map<FVulkanDescriptorSetsLayoutInfo::FSetLayout, FVulkanDescriptorSetLayoutEntry, FVulkanDescriptorSetsLayoutInfo::FSetLayoutHasher>;

		FVulkanDevice& Device;

		// Will not remove any entry from the cache, even when the layout is destroyed, since the handle may be reused by Vulkan and cause confusion. The cache will only be cleared when the device is destroyed.
		FVulkanDescriptorSetLayoutMap DLayoutMap;

		std::mutex Mutex;
	};

	// The runtime object of descriptor set layouts
	class FVulkanDescriptorSetsLayout
	{
	public:
		explicit FVulkanDescriptorSetsLayout(FVulkanDevice& InDevice, const FVulkanDescriptorSetsLayoutInfo& InInfo);

		auto GetInfo() const -> const FVulkanDescriptorSetsLayoutInfo& { return Info; }

		auto GetLayoutHandles() const -> const std::vector<vk::DescriptorSetLayout>& { return LayoutHandles; }
		auto GetUsage() const -> const FVulkanDescriptorPoolUsage& { return Usage; }
		auto GetSetUsage(size_t Index) const -> const FVulkanDescriptorPoolUsage& { return SetUsages[Index]; }
	private:
		const FVulkanDescriptorSetsLayoutInfo& Info;
		FVulkanDescriptorPoolUsage Usage;
		std::vector<FVulkanDescriptorPoolUsage> SetUsages;
		std::vector<vk::DescriptorSetLayout> LayoutHandles;
	};

	// Immutable after construction. PSOs borrow this layout from the pipeline state cache manager.
	class FVulkanLayout
	{
	public:
		FVulkanLayout(FVulkanDevice& InDevice, const FVulkanDescriptorSetsLayoutInfo& Info);
		~FVulkanLayout();
		FVulkanLayout(const FVulkanLayout&) = delete;
		auto operator=(const FVulkanLayout&) -> FVulkanLayout& = delete;

		auto GetDescriptorSetsLayout() const -> const FVulkanDescriptorSetsLayout& { return DSetsLayout; }
		auto GetPipelineLayout() const -> vk::PipelineLayout { return PipelineLayout; }

	private:
		FVulkanDevice& Device;
		FVulkanDescriptorSetsLayout DSetsLayout;
		std::shared_ptr<void> MetadataReservation;
		vk::PipelineLayout PipelineLayout{};
	};

	// Allocates descriptor sets from one Vulkan pool with bounded capacity.
	class FVulkanDescriptorPool
	{
	public:
		FVulkanDescriptorPool(FVulkanDevice* InDevice, const FVulkanDescriptorRequirements& InRequirements);
		~FVulkanDescriptorPool();

		auto GetHandle() const -> vk::DescriptorPool { return DescriptorPool; }
		auto GetMaxSets() const -> uint32 { return MaxDescriptorSets; }
		auto GetAllocatedSets() const -> uint32 { return NumAllocatedDescriptorSets; }
		auto AllocateSets(std::span<const vk::DescriptorSetLayout> Layouts,
			std::span<vk::DescriptorSet> OutSets) -> bool;
		auto Reset() -> void;

	private:
		FVulkanDevice* Device;

		vk::DescriptorPool DescriptorPool;

		uint32 MaxDescriptorSets;
		uint32 NumAllocatedDescriptorSets;
	};

	class FVulkanTypedDescriptorPoolSet
	{
	public:
		FVulkanTypedDescriptorPoolSet(const FVulkanDescriptorRequirements& InRequirements, uint64& InCapacity)
			: Requirements(InRequirements), Capacity(InCapacity) {}
		void AllocateDescriptorSets(FVulkanDevice& Device, std::span<const vk::DescriptorSetLayout> Layouts,
			std::span<vk::DescriptorSet> OutSets);
	private:
		friend class FVulkanDescriptorPoolSetContainer;
		FVulkanDescriptorRequirements Requirements;
		uint64& Capacity;
		std::vector<std::unique_ptr<FVulkanDescriptorPool>> Pools;
		size_t Current = 0;
	};

	class FVulkanDescriptorPoolSetContainer
	{
	public:
		// Typed pools borrow this container's capacity counter.
		FVulkanDescriptorPoolSetContainer() = default;
		FVulkanDescriptorPoolSetContainer(const FVulkanDescriptorPoolSetContainer&) = delete;
		FVulkanDescriptorPoolSetContainer& operator=(const FVulkanDescriptorPoolSetContainer&) = delete;
		FVulkanTypedDescriptorPoolSet& AcquireTypedPoolSet(const FVulkanDescriptorPoolUsage& Usage);
	private:
		friend class FVulkanDescriptorPoolsManager;
		void Reset();
		bool bUsed = true;
		uint64 LastFrameUsed = 0;
		uint64 Capacity = 0;
		std::unordered_map<uint32, FVulkanTypedDescriptorPoolSet> Groups;
	};

	class FVulkanDescriptorPoolsManager
	{
	public:
		~FVulkanDescriptorPoolsManager();
		FVulkanDescriptorPoolSetContainer& AcquirePoolSetContainer();
		void ReleasePoolSet(FVulkanDescriptorPoolSetContainer& Container);
		VULKANRHI_API bool GC();
	private:
		std::mutex Mutex;
		std::vector<std::unique_ptr<FVulkanDescriptorPoolSetContainer>> PoolSets;
		uint64 Frame = 0;
		Tasks::TTask<void> AsyncDeletionTask;
	};
} // namespace Durin::VulkanRHI
