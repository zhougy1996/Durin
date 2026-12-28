#include "VulkanShader.h"
#include "VulkanDescriptorSets.h"

#include "Backend/RHICreation.h"

#include "VulkanDevice.h"
#include "VulkanDiagnostics.h"
#include "VulkanDynamicRHI.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	FVulkanDescriptorPoolUsage::FVulkanDescriptorPoolUsage(const FVulkanDescriptorRequirements& InRequirements)
		: Requirements(InRequirements)
	{
		static std::mutex Mutex;
		static std::unordered_map<FVulkanDescriptorRequirements, uint32, FVulkanDescriptorRequirements::FHasher> IDs;
		std::lock_guard Lock(Mutex);
		require(Requirements.MaxSets && IDs.size() < UINT32_MAX);
		TypesUsageID = IDs.try_emplace(Requirements, static_cast<uint32>(IDs.size() + 1)).first->second;
	}

	FVulkanDescriptorSetsLayoutInfo::FVulkanDescriptorSetsLayoutInfo(FVulkanDevice& Device,
		const FRHIShader* First, const FRHIShader* Second)
	{
		const auto& Limits = Device.GetGpuProperties().limits;
		std::span<const FVulkanShader::FDescriptorBinding> A = static_cast<const FVulkanShader*>(First)->GetBindings();
		auto B = Second ? static_cast<const FVulkanShader*>(Second)->GetBindings() : std::span<const FVulkanShader::FDescriptorBinding>{};
		uint32 DynamicUniformBudget = Limits.maxDescriptorSetUniformBuffersDynamic;
		while (!A.empty() || !B.empty())
		{
			if (A.empty() || (!B.empty() && B.front().Address() < A.front().Address()))
				std::swap(A, B);
			const auto& Resource = A.front();
			auto Stages = Resource.Stage;
			if (!B.empty() && B.front().Address() == Resource.Address())
			{
				requiref(B.front().Type == Resource.Type && B.front().Count == Resource.Count,
					"Incompatible Vulkan descriptor set={} binding={}", Resource.Set, Resource.Slot);
				Stages |= B.front().Stage;
				B = B.subspan(1);
			}
			requiref(Resource.Set < Limits.maxBoundDescriptorSets,
				"Descriptor set {} exceeds maxBoundDescriptorSets {}", Resource.Set, Limits.maxBoundDescriptorSets);
			if (Resource.Set >= SetLayouts.size()) SetLayouts.resize(Resource.Set + 1);
			auto& Binding = SetLayouts[Resource.Set].LayoutBindings.emplace_back(
				Resource.Slot, Resource.Count, Resource.Type, ToVulkan_RHIBindingType(Resource.Type), Stages);
			A = A.subspan(1);
				if (Binding.Type == ERHIBindingType::UniformBuffer && Binding.ArraySize <= DynamicUniformBudget)
				{
					Binding.DescriptorType = vk::DescriptorType::eUniformBufferDynamic;
					DynamicUniformBudget -= Binding.ArraySize;
			}
		}
		for (auto& SetLayout : SetLayouts) SetLayout.GenerateHash();
	}

	FVulkanDescriptorSetLayoutCache::~FVulkanDescriptorSetLayoutCache()
	{
		for (const auto& Entry : DLayoutMap | std::views::values)
		{
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::DescriptorSetLayout, Entry.Handle);
		}
	}

	auto FVulkanDescriptorSetLayoutCache::GetOrCreateDescriptorSetLayout(const FVulkanDescriptorSetsLayoutInfo::FSetLayout& Layout) -> vk::DescriptorSetLayout
	{
		std::lock_guard Lock(Mutex);

		if (const auto It = DLayoutMap.find(Layout); It != DLayoutMap.end())
		{
			const FVulkanDescriptorSetLayoutEntry& FoundEntry = It->second;
			return FoundEntry.Handle;
		}
		// Resident entries remain valid until all creation tasks have joined.
		vk::DescriptorSetLayoutCreateInfo CreateInfo{};
		std::vector<vk::DescriptorSetLayoutBinding> Native;
		Native.reserve(Layout.LayoutBindings.size());
		for (const auto& Binding : Layout.LayoutBindings)
			Native.emplace_back(Binding.Slot, Binding.DescriptorType, Binding.ArraySize, ToVulkan_ShaderStageFlags(Binding.Stages));
		CreateInfo.setBindings(Native);

		FVulkanDescriptorSetLayoutEntry NewEntry;
		NewEntry.MetadataReservation = Device.ReserveNativeMetadata(512 + Layout.LayoutBindings.capacity() * sizeof(FVulkanDescriptorSetsLayoutInfo::FBinding));
		const auto Result = Device.GetHandle().createDescriptorSetLayout(&CreateInfo, nullptr, &NewEntry.Handle);
		if (Result != vk::Result::eSuccess)
			TerminateVulkanFailure(Result, "Vulkan descriptor set layout creation");
		Device.GetRHI().GetDebugUtils().NameObjectLazy(NewEntry.Handle,
			[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("DescriptorSetLayout"); });
		const auto [InsertedIt, bInserted] = DLayoutMap.emplace(Layout, NewEntry);
		check(bInserted);

		return NewEntry.Handle;
	}

	FVulkanDescriptorSetsLayout::FVulkanDescriptorSetsLayout(FVulkanDevice& InDevice, const FVulkanDescriptorSetsLayoutInfo& InInfo)
		: Info(InInfo)
	{
		FVulkanDescriptorRequirements Total;
		SetUsages.reserve(Info.GetLayouts().size());
		LayoutHandles.reserve(Info.GetLayouts().size());
		for (const auto& SetLayout : Info.GetLayouts())
		{
			LayoutHandles.push_back(InDevice.GetDescriptorSetLayoutCache().GetOrCreateDescriptorSetLayout(SetLayout));
			FVulkanDescriptorRequirements Requirements{.MaxSets = 1};
			for (const auto& Binding : SetLayout.LayoutBindings)
				Requirements[Binding.DescriptorType] += Binding.ArraySize;
			SetUsages.emplace_back(Requirements);
			Total.Add(Requirements);
		}
		if (Total.MaxSets) Usage = SetUsages.size() == 1 ? SetUsages.front() : FVulkanDescriptorPoolUsage(Total);
	}

	FVulkanLayout::FVulkanLayout(FVulkanDevice& InDevice, const FVulkanDescriptorSetsLayoutInfo& Desc)
		: Device(InDevice), DSetsLayout(InDevice, Desc)
	{
		const auto& Sets = DSetsLayout.GetInfo().GetLayouts();
		uint64 Bytes = 2048 + Sets.capacity() * sizeof(FVulkanDescriptorSetsLayoutInfo::FSetLayout)
			+ DSetsLayout.GetLayoutHandles().capacity() * sizeof(vk::DescriptorSetLayout)
			+ Sets.size() * sizeof(FVulkanDescriptorPoolUsage);
		for (const auto& Set : Sets) Bytes += Set.LayoutBindings.capacity() * sizeof(FVulkanDescriptorSetsLayoutInfo::FBinding);
		MetadataReservation = Device.ReserveNativeMetadata(Bytes);

		vk::PipelineLayoutCreateInfo Info;
		Info.setSetLayouts(DSetsLayout.GetLayoutHandles());
		const auto Result = Device.GetHandle().createPipelineLayout(&Info, nullptr, &PipelineLayout);
		if (Result != vk::Result::eSuccess)
			TerminateVulkanFailure(Result, "Vulkan pipeline layout creation");
		Device.GetRHI().GetDebugUtils().NameObjectLazy(PipelineLayout,
			[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("PipelineLayout"); });
	}

	FVulkanLayout::~FVulkanLayout()
	{
		Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::PipelineLayout, PipelineLayout);
	}

	FVulkanDescriptorPool::FVulkanDescriptorPool(FVulkanDevice* InDevice, const FVulkanDescriptorRequirements& InRequirements)
		: Device(InDevice)
		, MaxDescriptorSets(InRequirements.MaxSets)
		, NumAllocatedDescriptorSets(0)
	{
		std::vector<vk::DescriptorPoolSize> PoolSizes;
		for (size_t Index = 0; Index < InRequirements.Counts.size(); ++Index)
			if (InRequirements.Counts[Index])
				PoolSizes.emplace_back(static_cast<vk::DescriptorType>(Index), InRequirements.Counts[Index]);

		vk::DescriptorPoolCreateInfo CreateInfo;
		CreateInfo
			.setPoolSizes(PoolSizes)
			.setMaxSets(MaxDescriptorSets);
		DescriptorPool = Device->GetHandle().createDescriptorPool(CreateInfo);
		Device->GetRHI().GetDebugUtils().NameObjectLazy(DescriptorPool,
			[&] { return Device->GetRHI().GetDebugUtils().MakeInternalName("DescriptorPool"); });
		GVulkanMemoryBaselineTracker.RecordDescriptorPoolCreated(MaxDescriptorSets);
	}

	FVulkanDescriptorPool::~FVulkanDescriptorPool()
	{
		if (DescriptorPool)
		{
			GVulkanMemoryBaselineTracker.RecordDescriptorPoolDestroyed(
				MaxDescriptorSets, NumAllocatedDescriptorSets);
			Device->GetHandle().destroyDescriptorPool(DescriptorPool);
		}
	}

	auto FVulkanDescriptorPool::AllocateSets(std::span<const vk::DescriptorSetLayout> Layouts,
		std::span<vk::DescriptorSet> OutSets) -> bool
	{
		// All requests to this pool have the same type counts and layout count.
		if (Layouts.size() > MaxDescriptorSets - NumAllocatedDescriptorSets) return false;
		vk::DescriptorSetAllocateInfo Info;
		Info.setDescriptorPool(DescriptorPool).setSetLayouts(Layouts);
		vk::Result Result;
		{
			FVulkanDescriptorTimer Timer(FVulkanDescriptorTimings::Allocate);
			Result = Device->GetHandle().allocateDescriptorSets(&Info, OutSets.data());
		}
		if (Result == vk::Result::eErrorOutOfPoolMemory || Result == vk::Result::eErrorFragmentedPool)
			return false;
		if (Result != vk::Result::eSuccess) TerminateVulkanFailure(Result, "Vulkan descriptor allocation");
		NumAllocatedDescriptorSets += static_cast<uint32>(Layouts.size());
		GVulkanMemoryBaselineTracker.RecordDescriptorSetsAllocated(Layouts.size());
		return true;
	}

	auto FVulkanDescriptorPool::Reset() -> void
	{
		Device->GetHandle().resetDescriptorPool(DescriptorPool);
		GVulkanMemoryBaselineTracker.RecordDescriptorPoolReset(
			NumAllocatedDescriptorSets);
		NumAllocatedDescriptorSets = 0;
	}

	FVulkanTypedDescriptorPoolSet& FVulkanDescriptorPoolSetContainer::AcquireTypedPoolSet(const FVulkanDescriptorPoolUsage& Usage)
	{
		return Groups.try_emplace(Usage.GetTypesUsageID(), Usage.GetRequirements(), Capacity).first->second;
	}

	void FVulkanTypedDescriptorPoolSet::AllocateDescriptorSets(FVulkanDevice& Device,
		std::span<const vk::DescriptorSetLayout> Layouts, std::span<vk::DescriptorSet> OutSets)
	{
		require(Layouts.size() == Requirements.MaxSets && Layouts.size() == OutSets.size() && !Layouts.empty());
		while (Current < Pools.size())
		{
			if (Pools[Current]->AllocateSets(Layouts, OutSets)) return;
			++Current;
		}

		// Budget the whole container in native sets, independent of how many types it serves.
		constexpr uint64 MaxSetsPerContainer = 32ull * 65536;
		const uint64 Sets = uint64(Requirements.MaxSets) * DescriptorPoolAllocations(Current);
		requiref(Capacity + Sets <= MaxSetsPerContainer, "Vulkan descriptor pool capacity exceeded: {} + {}", Capacity, Sets);
		auto& Pool = Pools.emplace_back(std::make_unique<FVulkanDescriptorPool>(
			&Device, Requirements.ScaleToSetCapacity(static_cast<uint32>(Sets))));
		if (Capacity) ++Device.AccessPipelineCacheStatistics().Get().DescriptorPoolExpansions;
		Capacity += Sets;
		const bool Allocated = Pool->AllocateSets(Layouts, OutSets);
		requiref(Allocated, "Vulkan descriptor allocation failed in a fresh typed pool.");
	}

	void FVulkanDescriptorPoolSetContainer::Reset()
	{
		// Reclaim inactive groups and unused tails only after completion or cancellation.
		for (auto It = Groups.begin(); It != Groups.end();)
		{
			auto& Group = It->second;
			while (!Group.Pools.empty() && !Group.Pools.back()->GetAllocatedSets())
			{
				Capacity -= Group.Pools.back()->GetMaxSets();
				Group.Pools.pop_back();
			}
			if (Group.Pools.empty()) It = Groups.erase(It);
			else
			{
				for (const auto& Pool : Group.Pools) Pool->Reset();
				Group.Current = 0;
				++It;
			}
		}
	}

	FVulkanDescriptorPoolsManager::~FVulkanDescriptorPoolsManager()
	{
		if (AsyncDeletionTask.IsValid())
		{
			const bool Joined = AsyncDeletionTask.Wait(std::numeric_limits<double>::infinity());
			require(Joined);
		}
	}

	FVulkanDescriptorPoolSetContainer& FVulkanDescriptorPoolsManager::AcquirePoolSetContainer()
	{
		std::lock_guard Lock(Mutex);
		for (auto& Container : PoolSets)
		{
			if (Container->bUsed) continue;
			Container->bUsed = true;
			Container->LastFrameUsed = Frame;
			return *Container;
		}
		auto& Container = *PoolSets.emplace_back(std::make_unique<FVulkanDescriptorPoolSetContainer>());
		Container.LastFrameUsed = Frame;
		return Container;
	}

	void FVulkanDescriptorPoolsManager::ReleasePoolSet(FVulkanDescriptorPoolSetContainer& Container)
	{
		// Still exclusive until published. Never hold the manager lock across Vulkan calls.
		Container.Reset();
		std::lock_guard Lock(Mutex);
		require(Container.bUsed);
		Container.bUsed = false;
	}

	bool FVulkanDescriptorPoolsManager::GC()
	{
		// Age controls idle capacity only. GPU completion controls eligibility.
		constexpr uint64 IdleFrames = 2;
		std::unique_ptr<FVulkanDescriptorPoolSetContainer> Retired;
		{
			std::lock_guard Lock(Mutex);
			++Frame;
			if (AsyncDeletionTask.IsValid() && !AsyncDeletionTask.IsCompleted()) return false;
			for (size_t Index = PoolSets.size(); Index > 0; --Index)
			{
				auto& Container = PoolSets[Index - 1];
				if (Container->bUsed || Frame - Container->LastFrameUsed <= IdleFrames) continue;
				Retired = std::move(Container);
				PoolSets.erase(PoolSets.begin() + Index - 1);
				break;
			}
		}
		if (!Retired) return false;
		AsyncDeletionTask = Tasks::Launch("Vulkan.DeleteDescriptorPools",
			[Container = std::move(Retired)]() mutable { Container.reset(); }, Tasks::ETaskPriority::BackgroundNormal);
		return true;
	}
} // namespace Durin::VulkanRHI
