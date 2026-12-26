#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Local to one setup task. Each batch fills one compute group, including
	// ranges split across group boundaries. Only the final batch may be short.
	class FInstanceCullingLoadBalancer
	{
	public:
#define INSTANCE_CULLING_CONSTANT(Name, Value) static constexpr uint32 Name = Value;
#include "InstanceCullingLoadBalancer.inl"
#undef INSTANCE_CULLING_CONSTANT
		static constexpr uint32 OffsetLimit = 1u << (32 - CountBits);

		struct FPackedItem
		{
			uint32 OffsetAndCount;
			uint32 PayloadAndPrefix;

			auto GetInstanceDataOffset() const -> uint32 { return OffsetAndCount >> CountBits; }
			auto GetNumInstances() const -> uint32 { return OffsetAndCount & CountMask; }
			auto GetPayload() const -> uint32 { return PayloadAndPrefix >> PrefixBits; }
			auto GetBatchPrefix() const -> uint32 { return PayloadAndPrefix & PrefixMask; }
			auto operator==(const FPackedItem&) const -> bool = default;
		};

		struct FPackedBatch
		{
			uint32 FirstAndCount;
			auto GetFirstItem() const -> uint32 { return FirstAndCount >> CountBits; }
			auto GetNumItems() const -> uint32 { return FirstAndCount & CountMask; }
		};

		struct FCheckpoint
		{
			uint32 Instances;
			size_t NumItems;
			FPackedItem LastItem;
		};

		auto Reset() -> void
		{
			TotalInstances = 0;
			Items.clear();
			Batches.clear();
		}

		auto ReserveStorage(size_t NumBatches, size_t NumItems) -> void
		{
			Batches.reserve(NumBatches);
			Items.reserve(NumItems);
		}

		// UnCulled maps one source to one lane, even for consecutive IDs.
		auto AddSingle(uint32 Offset) -> void
		{
			check(Offset < OffsetLimit && Items.size() == TotalInstances);
			const uint32 Prefix = TotalInstances & PrefixMask;
			if (!Prefix) Batches.push_back({TotalInstances << CountBits});
			Items.push_back({(Offset << CountBits) | 1u, Prefix});
			++Batches.back().FirstAndCount;
			++TotalInstances;
		}

		auto Add(uint32 Offset, uint32 Count, uint32 Payload) -> void
		{
			check(uint64(Offset) + Count <= OffsetLimit && Payload < (1u << (32 - PrefixBits)));
			while (Count)
			{
				const uint32 Prefix = TotalInstances % ThreadGroupSize;
				const uint32 Length = std::min(Count, ThreadGroupSize - Prefix);
				if (!Prefix)
					Batches.push_back({static_cast<uint32>(Items.size()) << CountBits});
				// Adjacent source draws may already represent the same argument.
				if (Prefix && Items.back().GetPayload() == Payload
					&& Items.back().GetInstanceDataOffset() + Items.back().GetNumInstances() == Offset)
					Items.back().OffsetAndCount += Length;
				else
				{
					Items.push_back({(Offset << CountBits) | Length, (Payload << PrefixBits) | Prefix});
					++Batches.back().FirstAndCount;
				}
				TotalInstances += Length;
				Offset += Length;
				Count -= Length;
			}
		}

		auto Checkpoint() const -> FCheckpoint
		{
			return {TotalInstances, Items.size(), Items.empty() ? FPackedItem{} : Items.back()};
		}

		// A rejected argument can extend the open batch and start several more.
		auto Restore(FCheckpoint State) -> void
		{
			TotalInstances = State.Instances;
			Items.resize(State.NumItems);
			Batches.resize((TotalInstances + ThreadGroupSize - 1) / ThreadGroupSize);
			if (Items.empty()) return;
			Items.back() = State.LastItem;
			const uint32 First = Batches.back().GetFirstItem();
			Batches.back() = {(First << CountBits) | (static_cast<uint32>(Items.size()) - First)};
		}

		auto GetTotalNumInstances() const -> uint32 { return TotalInstances; }
		auto GetItems() const -> std::span<const FPackedItem> { return Items; }
		auto GetBatches() const -> std::span<const FPackedBatch> { return Batches; }

	private:
		uint32 TotalInstances = 0;
		std::vector<FPackedItem> Items;
		std::vector<FPackedBatch> Batches;
	};

	static_assert(sizeof(FInstanceCullingLoadBalancer::FPackedItem) == 8);
	static_assert(sizeof(FInstanceCullingLoadBalancer::FPackedBatch) == 4);
}
