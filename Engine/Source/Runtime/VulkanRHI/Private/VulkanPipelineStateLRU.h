#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "Templates/RefCounting.h"

namespace Durin::VulkanRHI
{
	// The device cache lock protects lookups and recency. Only the serialized
	// creator can reserve, publish or trim. Map nodes stay put across rehash.
	template<typename TKey, typename TPipeline, typename THasher>
	class TVulkanPipelineStateLRU
	{
		struct FEntry
		{
			TRefCountPtr<TPipeline> Pipeline;
			FEntry* Newer = nullptr;
			FEntry* Older = nullptr;
		};

		std::unordered_map<TKey, FEntry, THasher> Entries;
		FEntry* Newest = nullptr;
		FEntry* Oldest = nullptr;
		FEntry* Reserved = nullptr;

		auto Unlink(FEntry& Entry) -> void
		{
			if (Entry.Newer) Entry.Newer->Older = Entry.Older;
			else Newest = Entry.Older;
			if (Entry.Older) Entry.Older->Newer = Entry.Newer;
			else Oldest = Entry.Newer;
		}

		auto LinkNewest(FEntry& Entry) -> void
		{
			Entry.Newer = nullptr;
			Entry.Older = Newest;
			if (Newest) Newest->Newer = &Entry;
			else Oldest = &Entry;
			Newest = &Entry;
		}

		auto Evict(FEntry& Entry, FRHICacheStatistics& Stats) -> void
		{
			Unlink(Entry);
			if constexpr (requires { Entry.Pipeline->EvictNative(); }) Entry.Pipeline->EvictNative();
			const auto Removed = Entries.erase(Entry.Pipeline->GetKey());
			check(Removed == 1);
			++Stats.Evictions;
		}

	public:
		using FKey = TKey;
		TVulkanPipelineStateLRU() = default;
		TVulkanPipelineStateLRU(const TVulkanPipelineStateLRU&) = delete;
		auto operator=(const TVulkanPipelineStateLRU&) -> TVulkanPipelineStateLRU& = delete;

		auto Find(const TKey& Key, FRHICacheStatistics& Stats) -> TRefCountPtr<TPipeline>
		{
			auto It = Entries.find(Key);
			if (It == Entries.end() || &It->second == Reserved) return {};
			auto& Entry = It->second;
			if (&Entry != Newest)
			{
				Unlink(Entry);
				LinkNewest(Entry);
			}
			++Stats.Hits;
			return Entry.Pipeline;
		}

		// Hide the victim but keep its links intact. Concurrent hits on other
		// entries can move them to the front even if compilation later fails.
		auto ReserveSlot(const FRHICacheStatistics& Stats) -> void
		{
			check(!Reserved);
			if (Entries.size() < Stats.Capacity) return;
			Reserved = Oldest;
		}

		auto CancelReservation() -> void { Reserved = nullptr; }

		auto Publish(TKey Key, TRefCountPtr<TPipeline> Pipeline, FRHICacheStatistics& Stats) -> TRefCountPtr<TPipeline>
		{
			if (Reserved) Evict(*std::exchange(Reserved, nullptr), Stats);
			const auto [It, Inserted] = Entries.emplace(std::move(Key), FEntry{std::move(Pipeline)});
			check(Inserted);
			LinkNewest(It->second);
			Stats.Occupancy = Entries.size();
			return It->second.Pipeline;
		}

		auto TrimUnused(FRHICacheStatistics& Stats) -> void
		{
			check(!Reserved);
			constexpr size_t MaxUnusedPipelines = 64;
			size_t Unused = 0;
			for (auto* Entry = Newest; Entry;)
			{
				auto* Next = Entry->Older;
				if (Entry->Pipeline->GetRefCount() == 1 && ++Unused > MaxUnusedPipelines)
					Evict(*Entry, Stats);
				Entry = Next;
			}
			Stats.Occupancy = Entries.size();
		}
	};
}
