#include "RDG/RDGResourcePool.h"

#include "RDGResourceKeys.h"
#include "Logging/LogMacros.h"
#include "RHI.h"
#include "RHICapabilities.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "Templates/RefCounting.h"

namespace Durin
{
	using namespace RDGPrivate;

	namespace
	{
		constexpr uint64 RetainedPoolBudget = 640ull * 1024 * 1024;

		auto AddSaturated(uint64 Left, uint64 Right) -> uint64
		{
			return Right > std::numeric_limits<uint64>::max() - Left
				? std::numeric_limits<uint64>::max() : Left + Right;
		}

		auto MultiplySaturated(uint64 Left, uint64 Right) -> uint64
		{
			return Left != 0 && Right > std::numeric_limits<uint64>::max() / Left
				? std::numeric_limits<uint64>::max() : Left * Right;
		}

		auto GetLogicalTextureBytes(const FRHITextureDesc& Desc) -> uint64
		{
			uint32 Width = static_cast<uint32>(std::max(Desc.Extent.x, 1));
			uint32 Height = static_cast<uint32>(std::max(Desc.Extent.y, 1));
			uint32 Depth = std::max<uint16>(Desc.Depth, 1);
			uint64 Total = 0;
			for (uint32 Mip = 0; Mip < std::max<uint8>(Desc.NumMips, 1); ++Mip)
			{
				uint64 MipBytes = GetPixelFormatLayout(
					Desc.Format, Width, Height).DataSize;
				MipBytes = MultiplySaturated(MipBytes, Depth);
				MipBytes = MultiplySaturated(
					MipBytes, std::max<uint16>(Desc.ArraySize, 1));
				MipBytes = MultiplySaturated(
					MipBytes, std::max<uint8>(Desc.NumSamples, 1));
				Total = AddSaturated(Total, MipBytes);
				Width = std::max(Width / 2, 1u);
				Height = std::max(Height / 2, 1u);
				Depth = std::max(Depth / 2, 1u);
			}
			return Total;
		}
	} // namespace

	struct FRDGResourcePool::FState
	{
		struct FPoolEntry : FRefCountedObject
		{
			// Only the render thread acquires entries. Workers can only release them.
			auto IsFree() const -> bool { return HasUniqueReference(); }

			uint64 Sequence = 0;
			uint64 LogicalBytes = 0;
			uint32 ObservationTag = 0;
		};

		template<typename Descriptor, typename Resource>
		struct TEntry : FPoolEntry
		{
			Descriptor Key;
			Resource Physical;
		};

		struct FTextureEntry final : TEntry<FTextureDescriptorKey, FTextureRHIRef>
		{
			std::shared_ptr<FRHITextureViewCache> Views = std::make_shared<FRHITextureViewCache>();
		};

		// Stable compaction preserves sequence order. All indices are rebuilt once
		// after compaction; ordered bucket members preserve allocation order.
		template<typename Descriptor, typename EntryType>
		struct TPool final
		{
			using FEntry = EntryType;
			std::vector<TRefCountPtr<FEntry>> Entries;
			std::unordered_map<Descriptor, std::vector<size_t>, FDescriptorHash> Buckets;

			auto begin() { return Entries.begin(); }
			auto end() { return Entries.end(); }
			auto size() const -> size_t { return Entries.size(); }
			auto operator[](size_t Index) const -> const TRefCountPtr<FEntry>& { return Entries[Index]; }

			auto clear() -> void
			{
				Entries.clear();
				Buckets.clear();
			}

			auto IndexEntry(size_t Index) -> void
			{
				Buckets[Entries[Index]->Key].push_back(Index);
			}

			auto FindFree(const Descriptor& Key) const -> FEntry*
			{
				const auto Bucket = Buckets.find(Key);
				if (Bucket == Buckets.end()) return nullptr;
				for (size_t Index : Bucket->second)
					if (Entries[Index]->IsFree()) return Entries[Index].GetReference();
				return nullptr;
			}

			auto RebuildIndices() -> void
			{
				Buckets.clear();
				for (size_t Index = 0; Index < Entries.size(); ++Index)
					IndexEntry(Index);
			}

			template<typename Predicate>
			auto EraseIf(Predicate Remove) -> void
			{
				if (std::erase_if(Entries, Remove) != 0) RebuildIndices();
			}

			auto Add(TRefCountPtr<FEntry> Entry) -> void
			{
				Entries.push_back(std::move(Entry));
				IndexEntry(Entries.size() - 1);
			}
		};
		using FBufferEntry = TEntry<FBufferDescriptorKey, FBufferRHIRef>;
		TPool<FTextureDescriptorKey, FTextureEntry> Textures;
		TPool<FBufferDescriptorKey, FBufferEntry> Buffers;
		uint64 NextSequence = 0;
		bool bOverBudget = false;
		uint64 RetainedBytes = 0;
	};

	namespace
	{
		// Both ordinary reuse and native aliasing consume RDG's inclusive physical
		// intervals in acquire order. Only the compatibility key and slot payload differ.
		template<typename KeyType, typename Payload>
		class TAllocationSchedule
		{
			struct FSlot
			{
				uint32 End;
				Payload Value{};
			};
			std::unordered_map<KeyType, std::vector<FSlot>, FDescriptorHash> Slots;

		public:
			auto Acquire(const KeyType& Key, const FRDGAllocationRequest& Request) -> Payload&
			{
				auto& Candidates = Slots[Key];
				const auto End = Request.bExtracted ? UINT32_MAX : Request.End;
				for (auto& Slot : Candidates)
				{
					if (Slot.End >= Request.Begin) continue;
					Slot.End = End;
					return Slot.Value;
				}
				return Candidates.emplace_back(FSlot{End}).Value;
			}
		};
	}

	struct FRDGResourcePool::FSchedule
	{
		struct FScope final : FRDGReservation
		{
			std::vector<TRefCountPtr<const FState::FPoolEntry>> Active;
		};

		// Pin each selected object before another miss can trigger budget eviction.
		// Only the pins escape scheduling. Workers never touch the pool or slot maps.
		FScope& Scope;
		TAllocationSchedule<FTextureDescriptorKey, FState::FTextureEntry*> Textures;
		TAllocationSchedule<FBufferDescriptorKey, FState::FBufferEntry*> Buffers;
	};

	FRDGResourcePool::FRDGResourcePool()
		: State(std::make_unique<FState>())
	{
	}

	FRDGResourcePool::~FRDGResourcePool() = default;

	auto FRDGResourcePool::GetObservedRetainedBytes_RenderThread(uint32 ObservationTag) const -> uint64
	{
		check(IsInRenderingThread());
		uint64 Total = 0;
		for (const auto& Entry : State->Textures)
			if (Entry->ObservationTag == ObservationTag)
				Total = AddSaturated(Total, Entry->LogicalBytes);
		for (const auto& Entry : State->Buffers)
			if (Entry->ObservationTag == ObservationTag)
				Total = AddSaturated(Total, Entry->LogicalBytes);
		return Total;
	}

	auto FRDGResourcePool::Release_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->Textures.clear();
		State->Buffers.clear();
		State->bOverBudget = false;
		State->NextSequence = 0;
		State->RetainedBytes = 0;
	}

	namespace
	{
		// Native aliases share storage, but each has its own handle and view cache.
		void CreateAlias(const FRDGAllocationRequest& Request, FRDGBacking& Backing, const FRDGBacking& Root)
		{
			Backing.Kind = ERDGBackingKind::Transient;
			Backing.AliasRoot = Root.AliasRoot;
			Backing.PhysicalAllocationId = Root.PhysicalAllocationId;
			Backing.AllocationDisposition = "transient-alias";
			if (Request.Kind == ERDGResourceKind::Texture)
			{
				auto Desc = FRHITextureCreateDesc::Create("RDGTexture", Request.TextureDesc.Dimension);
				static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
				Desc.Aliasing = ERHITransientAliasing::Enabled;
				Backing.Texture = GDynamicRHI->RHICreateAliasedTexture(Desc, Root.Texture);
			}
			else
			{
				auto Desc = FRHIBufferCreateDesc::Create("RDGBuffer", Request.BufferDesc);
				Desc.Aliasing = ERHITransientAliasing::Enabled;
				Backing.Buffer = GDynamicRHI->RHICreateAliasedBuffer(Desc, Root.Buffer);
			}
		}
	}

	auto FRDGResourcePool::Reserve(std::span<const FRDGAllocationRequest> Requests, FRDGPlacementWriter& Writer)
		-> std::unique_ptr<FRDGReservation>
	{
		check(IsInRenderingThread());
		auto Scope = std::make_unique<FSchedule::FScope>();
		Scope->Active.reserve(Requests.size());
		FSchedule Schedule{*Scope};

		// Look ahead only to distinguish actual shared slots from singletons.
		// Singleton and declined allocations use the same ordinary pool sweep.
		std::vector<uint32> Roots;
		if (Requests.size() > 1 && GDynamicRHI->RHISupportsTransientAliasing())
		{
			Roots.resize(Requests.size(), UINT32_MAX);
			const auto* Caps = GDynamicRHI->RHIGetCapabilities();
			TAllocationSchedule<FTextureDescriptorKey, std::optional<uint32>> Textures;
			TAllocationSchedule<FBufferDescriptorKey, std::optional<uint32>> Buffers;
			for (uint32 Index = 0; Index < Requests.size(); ++Index)
			{
				const auto& Request = Requests[Index];
				if (!Request.bDiscardAtEnd || Request.bExtracted) continue;
				const bool bTexture = Request.Kind == ERDGResourceKind::Texture;
				const auto& Buffer = Request.BufferDesc;
				if (!bTexture && (EnumHasAnyFlags(Buffer.Usage, EBufferUsageFlags::Dynamic | EBufferUsageFlags::KeepCPUAccessible)
					|| (Caps && Buffer.Size < Caps->MinTransientBufferAliasingBytes))) continue;

				auto& Tail = bTexture ? Textures.Acquire(MakeStorageKey(Request.TextureDesc, true), Request)
					: Buffers.Acquire({Buffer.Size, Buffer.Stride, Buffer.Usage, true}, Request);
				if (Tail)
				{
					const auto Prior = *Tail;
					if (Roots[Prior] == UINT32_MAX) Roots[Prior] = Prior;
					Roots[Index] = Roots[Prior];
				}
				Tail = Index;
			}
		}
		for (uint32 Index = 0; Index < Requests.size(); ++Index)
		{
			const auto& Request = Requests[Index];
			auto& Backing = Writer.Bind(Request.ResourceId);
			const uint32 Root = Roots.empty() ? UINT32_MAX : Roots[Index];
			if (Root == Index && BorrowStorage(Request, Backing, true, Schedule))
			{
				Backing.Kind = ERDGBackingKind::Transient;
				Backing.AliasRoot = Request.ResourceId;
				continue;
			}
			if (Root != UINT32_MAX && Root != Index)
			{
				const auto& Source = Writer[Requests[Root].ResourceId];
				if (Source.Kind == ERDGBackingKind::Transient)
				{
					CreateAlias(Request, Backing, Source);
					continue;
				}
			}
			const bool bAcquired = BorrowStorage(Request, Backing, false, Schedule);
			require(bAcquired);
		}
		return Scope;
	}

	auto FRDGResourcePool::BorrowStorage(const FRDGAllocationRequest& Request, FRDGBacking& Backing,
		bool bAliasable, FSchedule& Schedule) -> bool
	{
		auto TextureDesc = FRHITextureCreateDesc::Create("RDGTexture", Request.TextureDesc.Dimension);
		static_cast<FRHITextureDesc&>(TextureDesc) = Request.TextureDesc;
		auto BufferDesc = FRHIBufferCreateDesc::Create("RDGBuffer", Request.BufferDesc);
		TextureDesc.Aliasing = BufferDesc.Aliasing = bAliasable ? ERHITransientAliasing::Enabled : ERHITransientAliasing::Disabled;
		const bool bTexture = Request.Kind == ERDGResourceKind::Texture;
		const uint64 Bytes = bTexture ? GetLogicalTextureBytes(TextureDesc) : Request.BufferDesc.Size;
		auto MakeRoom = [&] {
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Allocator.MakeRoom");
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={} retained={}", Bytes, State->RetainedBytes));
			// Evict oldest idle entries across both descriptor pools.
			size_t TextureIndex = 0, BufferIndex = 0;
			std::unordered_set<uint64> Evicted;
			auto SkipBusy = [](auto& Pool, size_t& Index) {
				while (Index < Pool.size() && !Pool[Index]->IsFree()) ++Index;
			};
			const auto Target = RetainedPoolBudget - std::min(Bytes, RetainedPoolBudget);
			while (State->RetainedBytes > Target)
			{
				SkipBusy(State->Textures, TextureIndex);
				SkipBusy(State->Buffers, BufferIndex);
				if (TextureIndex == State->Textures.size() && BufferIndex == State->Buffers.size()) break;
				auto Select = [&](const auto& Entry) {
					Evicted.insert(Entry->Sequence);
					State->RetainedBytes -= Entry->LogicalBytes;
				};
				if (BufferIndex == State->Buffers.size() || (TextureIndex < State->Textures.size()
					&& State->Textures[TextureIndex]->Sequence < State->Buffers[BufferIndex]->Sequence))
					Select(State->Textures[TextureIndex++]);
				else Select(State->Buffers[BufferIndex++]);
			}
			if (!Evicted.empty())
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Allocator.Evict");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("entries={} retained={}", Evicted.size(), State->RetainedBytes));
				// Drop pool references now. The normal RHI end-frame deletion pass
				// drains final releases without closing the submission during recording.
				auto Remove = [&](const auto& Entry) { return Evicted.contains(Entry->Sequence); };
				State->Textures.EraseIf(Remove);
				State->Buffers.EraseIf(Remove);
			}
		};
		auto Borrow = [&](auto& Pool, auto& Slots, const auto& Key, auto Create, auto Bind) {
			using FEntry = typename std::remove_reference_t<decltype(Pool)>::FEntry;
			// A transient root already has its complete chain. A rejected root
			// falls back to the same ordinary schedule as a singleton.
			FEntry* Root = nullptr;
			auto& Entry = bAliasable ? Root : Slots.Acquire(Key, Request);
			const bool bNewSlot = !Entry;
			if (bNewSlot) Entry = Pool.FindFree(Key);
			if (Entry)
			{
				Backing.bReborrowed = bNewSlot && !bAliasable;
				Backing.AllocationDisposition = "reuse-hit";
			}
			else
			{
				MakeRoom();
				auto Fresh = MakeRefCount<FEntry>();
				Entry = Fresh.GetReference();
				Entry->Key = Key;
				Entry->Physical = Create();
				if (!Entry->Physical && bAliasable) return false;
				requiref(Entry->Physical, "RDG allocation failed for resource {} ({} bytes).", Request.ResourceId, Bytes);
				Backing.AllocationDisposition = "reuse-miss";
				Entry->Sequence = State->NextSequence++;
				Entry->LogicalBytes = Bytes;
				Pool.Add(std::move(Fresh));
				State->RetainedBytes = AddSaturated(State->RetainedBytes, Bytes);
			}
			Entry->ObservationTag = Request.ObservationTag;
			Backing.PhysicalAllocationId = Entry->Sequence + 1;
			Bind(*Entry);
			if (Request.bExtracted)
			{
				const auto Id = Backing.PhysicalAllocationId;
				Entry = nullptr;
				Pool.EraseIf([Id](const auto& Item) { return Item->Sequence + 1 == Id; });
				State->RetainedBytes -= Bytes;
			}
			else if (bNewSlot) Schedule.Scope.Active.emplace_back(Entry);
			return true;
		};
		auto& Commands = FRHICommandListImmediate::Get();
		auto AcquireRoot = [&]() {
			if (bTexture)
				return Borrow(State->Textures, Schedule.Textures, MakeDescriptorKey(TextureDesc, bAliasable),
					[&] { return bAliasable ? GDynamicRHI->RHITryCreateTransientTextureRoot(Commands, TextureDesc)
						: GDynamicRHI->RHICreateTexture(Commands, TextureDesc); },
					[&](const auto& Entry) { Backing.Texture = Entry.Physical; Backing.TextureViews = Entry.Views; });
			return Borrow(State->Buffers, Schedule.Buffers, FBufferDescriptorKey{BufferDesc.Size, BufferDesc.Stride, BufferDesc.Usage, bAliasable},
				[&] { return bAliasable ? GDynamicRHI->RHITryCreateTransientBufferRoot(Commands, BufferDesc)
					: GDynamicRHI->RHICreateBuffer(Commands, BufferDesc); },
				[&](const auto& Entry) { Backing.Buffer = Entry.Physical; });
		};
		if (!AcquireRoot()) return false;
		if (!bAliasable) Backing.Kind = ERDGBackingKind::Pooled;
		const bool bOverBudget = State->RetainedBytes > RetainedPoolBudget;
		if (bOverBudget && !State->bOverBudget)
			DURIN_WARN("RDG pool exceeds its {} byte budget ({} retained).", RetainedPoolBudget, State->RetainedBytes);
		State->bOverBudget = bOverBudget;
		return true;
	}
} // namespace Durin
