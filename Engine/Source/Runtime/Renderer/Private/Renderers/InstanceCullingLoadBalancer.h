#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"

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
		static constexpr uint32 PayloadLimit = 1u << (32 - PrefixBits);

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

		void Add(uint32 Offset, uint32 Count, uint32 Payload)
		{
			check(uint64(Offset) + Count <= OffsetLimit && Payload < PayloadLimit);
			while (Count)
			{
				const uint32 Prefix = TotalInstances % ThreadGroupSize;
				const uint32 Length = std::min(Count, ThreadGroupSize - Prefix);
				// Adjacent source draws may already represent the same argument.
				if (Prefix && Items.back().GetPayload() == Payload
					&& Items.back().GetInstanceDataOffset() + Items.back().GetNumInstances() == Offset)
					Items.back().OffsetAndCount += Length;
				else
				{
					if (!Prefix) Batches.push_back({static_cast<uint32>(Items.size()) << CountBits});
					Items.push_back({(Offset << CountBits) | Length, (Payload << PrefixBits) | Prefix});
					++Batches.back().FirstAndCount;
				}
				TotalInstances += Length;
				Offset += Length;
				Count -= Length;
			}
		}

		auto GetTotalNumInstances() const -> uint32 { return TotalInstances; }
		// Item spans are setup-only. RDG takes their storage at resource
		// resolution, while the compact batch table still describes the work.
		auto TakeItems() -> std::vector<FPackedItem> { return std::move(Items); }
		auto GetNumItems() const -> uint32 { return static_cast<uint32>(Items.size()); }
		auto GetItems() const -> const std::vector<FPackedItem>& { return Items; }
		auto GetBatches() const -> const std::vector<FPackedBatch>& { return Batches; }

	private:
		uint32 TotalInstances = 0;
		std::vector<FPackedItem> Items;
		std::vector<FPackedBatch> Batches;
	};

	// One lane per source. Batch boundaries and prefixes follow from the
	// view-local index, so setup only has to retain the original scene IDs.
	class FUnCulledInstanceLoadBalancer
	{
		using FBalancer = FInstanceCullingLoadBalancer;

	public:
		RENDERER_API static auto FillItems(std::span<const uint32> Source, std::span<std::byte> Destination) noexcept -> void;

		auto AddSingle(uint32 Id) -> void
		{
			check(Id < FBalancer::OffsetLimit && Count == Ids.size());
			Ids.push_back(Id);
			++Count;
		}
		auto GetTotalNumInstances() const -> uint32 { return Count; }
		auto GetNumBatches() const -> uint32 { return (Count + FBalancer::ThreadGroupSize - 1) / FBalancer::ThreadGroupSize; }
		auto GetBatch(uint32 Index) const -> FBalancer::FPackedBatch
		{
			check(Index < GetNumBatches());
			const uint32 First = Index * FBalancer::ThreadGroupSize;
			return {(First << FBalancer::CountBits) | std::min(Count - First, FBalancer::ThreadGroupSize)};
		}
		auto TakeIds() -> std::vector<uint32> { return std::move(Ids); }

	private:
		std::vector<uint32> Ids;
		uint32 Count = 0;
	};

	static_assert(sizeof(FInstanceCullingLoadBalancer::FPackedItem) == 8);
	static_assert(sizeof(FInstanceCullingLoadBalancer::FPackedBatch) == 4);
}
