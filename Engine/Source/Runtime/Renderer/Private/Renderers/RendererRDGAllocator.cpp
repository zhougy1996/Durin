#include "Renderers/RendererRDGAllocator.h"

#include "Logging/LogMacros.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	namespace
	{
		constexpr uint64 RetainedPoolBudget = 640ull * 1024 * 1024;

		struct FTextureDescriptorKey final
		{
			ETextureDimension Dimension = ETextureDimension::Texture2D;
			ETextureCreateFlags Flags = ETextureCreateFlags::None;
			EPixelFormat Format = EPixelFormat::Unknown;
			FIntPoint Extent{1, 1};
			uint16 Depth = 1;
			uint16 ArraySize = 1;
			uint8 NumMips = 1;
			uint8 NumSamples = 1;
			EClearBinding ClearBinding = EClearBinding::None;
			std::array<uint32, 4> ClearValue{};
			bool bAliasable = false;

			auto operator==(const FTextureDescriptorKey&) const -> bool = default;
		};

		struct FBufferDescriptorKey final
		{
			uint32 Size = 0;
			uint32 Stride = 0;
			EBufferUsageFlags Usage = EBufferUsageFlags::None;
			bool bAliasable = false;

			auto operator==(const FBufferDescriptorKey&) const -> bool = default;
		};

		// Hash semantic fields only: descriptor struct padding is not identity.
		struct FDescriptorHash final
		{
			static auto Combine(size_t& Hash, uint64 Value) -> void
			{
				Hash ^= std::hash<uint64>{}(Value) + size_t(0x9e3779b9)
					+ (Hash << 6) + (Hash >> 2);
			}

			auto operator()(const FTextureDescriptorKey& Key) const -> size_t
			{
				size_t Hash = 0;
				for (uint64 Value : {uint64(Key.Dimension), uint64(Key.Flags),
					uint64(Key.Format), uint64(Key.Extent.x), uint64(Key.Extent.y),
					uint64(Key.Depth), uint64(Key.ArraySize), uint64(Key.NumMips),
					uint64(Key.NumSamples), uint64(Key.ClearBinding)})
					Combine(Hash, Value);
				for (uint32 Value : Key.ClearValue)
					Combine(Hash, Value);
				Combine(Hash, Key.bAliasable);
				return Hash;
			}

			auto operator()(const FBufferDescriptorKey& Key) const -> size_t
			{
				size_t Hash = 0;
				Combine(Hash, Key.Size);
				Combine(Hash, Key.Stride);
				Combine(Hash, uint64(Key.Usage));
				Combine(Hash, Key.bAliasable);
				return Hash;
			}
		};

		auto MakeDescriptorKey(const FRHITextureDesc& Desc, bool bAliasable = false)
			-> FTextureDescriptorKey
		{
			FTextureDescriptorKey Key{
				.Dimension = Desc.Dimension,
				.Flags = Desc.Flags,
				.Format = Desc.Format,
				.Extent = Desc.Extent,
				.Depth = Desc.Depth,
				.ArraySize = Desc.ArraySize,
				.NumMips = Desc.NumMips,
				.NumSamples = Desc.NumSamples,
				.ClearBinding = Desc.ClearValue.Binding,
				.bAliasable = bAliasable};
			// Hash and compare only the active fields. Both signs of zero denote the same clear.
			const auto FloatKey = [](float Value) { return Value == 0.0f ? 0u : std::bit_cast<uint32>(Value); };
			const auto& Clear = Desc.ClearValue.ClearValue;
			switch (Key.ClearBinding)
			{
			case EClearBinding::Color:
				std::ranges::transform(Clear.Color, Key.ClearValue.begin(), FloatKey);
				break;
			case EClearBinding::DepthStencil:
				Key.ClearValue = {FloatKey(Clear.DSValue.Depth), Clear.DSValue.Stencil};
				break;
			case EClearBinding::None:
				break;
			}
			return Key;
		}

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

	struct FRendererRDGAllocator::FState
	{
		template<typename Descriptor, typename Resource>
		struct TEntry
		{
			Descriptor Key;
			auto IsIdle() const -> bool { return !Borrowers && (!Retirement || Retirement->IsReusable()); }

			uint32 Borrowers = 0;
			Resource Physical;
			std::shared_ptr<const FRDGAllocationRetirement> Retirement;
			uint64 Sequence = 0;
			uint64 LogicalBytes = 0;
			uint32 ObservationTag = 0;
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
			struct FBucket final
			{
				std::set<size_t> Physical;
			};
			std::vector<FEntry> Entries;
			std::unordered_map<Descriptor, FBucket, FDescriptorHash> Buckets;
			std::unordered_map<uint64, size_t> AllocationIndices;

			auto begin() { return Entries.begin(); }
			auto end() { return Entries.end(); }
			auto size() const -> size_t { return Entries.size(); }
			auto operator[](size_t Index) -> FEntry& { return Entries[Index]; }

			auto clear() -> void
			{
				Entries.clear();
				Buckets.clear();
				AllocationIndices.clear();
			}

			auto IndexEntry(size_t Index) -> void
			{
				const auto& Entry = Entries[Index];
				AllocationIndices.emplace(Entry.Sequence + 1, Index);
				auto& Bucket = Buckets[Entry.Key];
				Bucket.Physical.insert(Bucket.Physical.end(), Index);
			}

			auto RebuildIndices() -> void
			{
				Buckets.clear();
				AllocationIndices.clear();
				for (size_t Index = 0; Index < Entries.size(); ++Index)
					IndexEntry(Index);
			}

			template<typename Predicate>
			auto EraseIf(Predicate Remove) -> void
			{
				if (std::erase_if(Entries, Remove) != 0) RebuildIndices();
			}

			auto Find(uint64 AllocationId) -> FEntry*
			{
				const auto It = AllocationIndices.find(AllocationId);
				return It == AllocationIndices.end() ? nullptr : &Entries[It->second];
			}

			auto Add(FEntry Entry) -> FEntry*
			{
				Entries.push_back(std::move(Entry));
				IndexEntry(Entries.size() - 1);
				return &Entries.back();
			}
		};
		TPool<FTextureDescriptorKey, FTextureEntry> Textures;
		TPool<FBufferDescriptorKey, TEntry<FBufferDescriptorKey, FBufferRHIRef>> Buffers;
		uint64 NextSequence = 0;
		bool bOverBudget = false;
		uint64 RetainedBytes = 0;
	};

	FRendererRDGAllocator::FRendererRDGAllocator()
		: State(std::make_unique<FState>())
	{
	}

	FRendererRDGAllocator::~FRendererRDGAllocator() = default;

	auto FRendererRDGAllocator::GetObservedRetainedBytes_RenderThread(
		ERDGAllocationObservation Observation) const -> uint64
	{
		check(Observation < ERDGAllocationObservation::Count);
		uint64 Total = 0;
		for (const auto& Entry : State->Textures)
			if (Entry.Physical
				&& Entry.ObservationTag == static_cast<uint32>(Observation))
				Total = AddSaturated(Total, Entry.LogicalBytes);
		for (const auto& Entry : State->Buffers)
			if (Entry.Physical
				&& Entry.ObservationTag == static_cast<uint32>(Observation))
				Total = AddSaturated(Total, Entry.LogicalBytes);
		return Total;
	}

	auto FRendererRDGAllocator::Release_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->Textures.clear();
		State->Buffers.clear();
		State->bOverBudget = false;
		State->NextSequence = 0;
		State->RetainedBytes = 0;
	}

	auto FRendererRDGAllocator::Acquire(const FRDGAllocationRequest& Request,
		std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> void
	{
		check(IsInRenderingThread());
		const bool bAcquired = BorrowStorage(Request, false, std::move(Retirement), Backing);
		require(bAcquired);
	}

	auto FRendererRDGAllocator::TryAcquireTransient(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
		std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> bool
	{
		check(IsInRenderingThread());
		if (!Source)
			return GDynamicRHI->RHISupportsTransientAliasing() && BorrowStorage(Request, true, std::move(Retirement), Backing);

		Backing.PhysicalAllocationId = Source->PhysicalAllocationId;
		Backing.AllocationDisposition = "transient-alias";
		if (Request.Kind == ERDGResourceKind::Texture)
		{
			auto Desc = FRHITextureCreateDesc::Create("RDGTexture", Request.TextureDesc.Dimension);
			static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
			Desc.Aliasing = ERHITransientAliasing::Enabled;
			Backing.Texture = GDynamicRHI->RHICreateAliasedTexture(Desc, Source->Texture);
			++State->Textures.Find(Backing.PhysicalAllocationId)->Borrowers;
		}
		else
		{
			auto Desc = FRHIBufferCreateDesc::Create("RDGBuffer", Request.BufferDesc);
			Desc.Aliasing = ERHITransientAliasing::Enabled;
			Backing.Buffer = GDynamicRHI->RHICreateAliasedBuffer(Desc, Source->Buffer);
			++State->Buffers.Find(Backing.PhysicalAllocationId)->Borrowers;
		}
		return true;
	}

	auto FRendererRDGAllocator::BorrowStorage(const FRDGAllocationRequest& Request, bool bAliasable,
		std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> bool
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
				while (Index < Pool.size() && !Pool[Index].IsIdle()) ++Index;
			};
			const auto Target = RetainedPoolBudget - std::min(Bytes, RetainedPoolBudget);
			while (State->RetainedBytes > Target)
			{
				SkipBusy(State->Textures, TextureIndex);
				SkipBusy(State->Buffers, BufferIndex);
				if (TextureIndex == State->Textures.size() && BufferIndex == State->Buffers.size()) break;
				auto Select = [&](const auto& Entry) {
					Evicted.insert(Entry.Sequence);
					State->RetainedBytes -= Entry.LogicalBytes;
				};
				if (BufferIndex == State->Buffers.size() || (TextureIndex < State->Textures.size()
					&& State->Textures[TextureIndex].Sequence < State->Buffers[BufferIndex].Sequence))
					Select(State->Textures[TextureIndex++]);
				else Select(State->Buffers[BufferIndex++]);
			}
			if (!Evicted.empty())
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Allocator.Evict");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("entries={} retained={}", Evicted.size(), State->RetainedBytes));
				// Drop pool references now. The normal RHI end-frame deletion pass
				// drains final releases without closing the submission during recording.
				auto Remove = [&](const auto& Entry) { return Evicted.contains(Entry.Sequence); };
				State->Textures.EraseIf(Remove);
				State->Buffers.EraseIf(Remove);
			}
		};
		auto Borrow = [&](auto& Pool, const auto& Key, auto Create, auto Bind) {
			typename std::remove_reference_t<decltype(Pool)>::FEntry* Entry = nullptr;
			bool bPriorRootPending = false;
			const auto Bucket = Pool.Buckets.find(Key);
			if (Bucket != Pool.Buckets.end())
				for (size_t Index : Bucket->second.Physical)
				{
					auto& Available = Pool[Index];
					if (Available.Borrowers) continue;
					if (Available.Retirement && !Available.Retirement->IsReusable())
					{
						bPriorRootPending |= Available.Retirement != Retirement;
						continue;
					}
					Entry = &Available;
					break;
				}
			if (Entry)
			{
				Backing.AllocationDisposition = "reuse-hit";
			}
			else
			{
				// Avoid growing the transient cache for every frame in flight.
				if (bAliasable && bPriorRootPending) return false;
				MakeRoom();
				typename std::remove_reference_t<decltype(Pool)>::FEntry Fresh;
				Fresh.Key = Key;
				Fresh.Physical = Create();
				if (!Fresh.Physical && bAliasable) return false;
				requiref(Fresh.Physical, "RDG allocation failed for resource {} ({} bytes).", Request.ResourceId, Bytes);
				Backing.AllocationDisposition = "reuse-miss";
				Fresh.Sequence = State->NextSequence++;
				Fresh.LogicalBytes = Bytes;
				Entry = Pool.Add(std::move(Fresh));
				State->RetainedBytes = AddSaturated(State->RetainedBytes, Bytes);
			}
			++Entry->Borrowers;
			Entry->ObservationTag = Request.ObservationTag;
			Entry->Retirement = std::move(Retirement);
			Backing.PhysicalAllocationId = Entry->Sequence + 1;
			Bind(*Entry);
			if (Request.bExtracted)
			{
				const auto Id = Backing.PhysicalAllocationId;
				Pool.EraseIf([Id](const auto& Item) { return Item.Sequence + 1 == Id; });
				State->RetainedBytes -= Bytes;
			}
			return true;
		};
		auto& Commands = FRHICommandListImmediate::Get();
		auto AcquireRoot = [&]() {
			if (bTexture)
				return Borrow(State->Textures, MakeDescriptorKey(TextureDesc, bAliasable),
					[&] { return bAliasable ? GDynamicRHI->RHITryCreateTransientTextureRoot(Commands, TextureDesc)
						: GDynamicRHI->RHICreateTexture(Commands, TextureDesc); },
					[&](const auto& Entry) { Backing.Texture = Entry.Physical; Backing.TextureViews = Entry.Views; });
			return Borrow(State->Buffers, FBufferDescriptorKey{BufferDesc.Size, BufferDesc.Stride, BufferDesc.Usage, bAliasable},
				[&] { return bAliasable ? GDynamicRHI->RHITryCreateTransientBufferRoot(Commands, BufferDesc)
					: GDynamicRHI->RHICreateBuffer(Commands, BufferDesc); },
				[&](const auto& Entry) { Backing.Buffer = Entry.Physical; });
		};
		if (!AcquireRoot()) return false;
		Backing.bPooled = !bAliasable && (bTexture || !EnumHasAnyFlags(BufferDesc.Usage,
			EBufferUsageFlags::Dynamic | EBufferUsageFlags::KeepCPUAccessible));
		const bool bOverBudget = State->RetainedBytes > RetainedPoolBudget;
		if (bOverBudget && !State->bOverBudget)
			DURIN_WARN("RDG pool exceeds its {} byte budget ({} retained).", RetainedPoolBudget, State->RetainedBytes);
		State->bOverBudget = bOverBudget;
		return true;
	}

	auto FRendererRDGAllocator::Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void
	{
		if (Request.bExtracted) return;
		auto Return = [&](auto& Pool) {
			auto* Entry = Pool.Find(Backing.PhysicalAllocationId);
			check(Entry && Entry->Borrowers);
			--Entry->Borrowers;
		};
		if (Backing.Texture) Return(State->Textures);
		else Return(State->Buffers);
	}
} // namespace Durin
