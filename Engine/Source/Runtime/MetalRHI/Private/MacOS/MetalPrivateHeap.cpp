#include "MetalPrivateHeap.h"
#include "MetalAutoreleasePool.h"
#include "RHIResources.h"
#include <objc/runtime.h>

namespace Durin
{
	// The pool serializes allocation and trimming. Releases can happen on
	// any completion thread and need no callback into the pool.
	struct FMetalPlacementPage
	{
		NS::SharedPtr<MTL::Heap> Heap;
		std::vector<std::weak_ptr<FMetalPlacement>> Ranges;
		bool bIdle = false;
	};

	FMetalPlacement::FMetalPlacement(std::shared_ptr<FMetalPlacementPage> InPage, uint64 InOffset, uint64 InSize)
		: Offset(InOffset), Size(InSize), Page(std::move(InPage)) {}

	FMetalPlacement::~FMetalPlacement()
	{
		const FMetalAutoreleasePool Pool;
		Page.reset();
	}

	namespace
	{
		// A blit or a view can retain only the Metal object. Attach the lease
		// to that object's lifetime as well, without retaining the object back.
		template<class Resource>
		auto RetainRange(Resource* Handle, std::shared_ptr<const FMetalPlacement> Range)
		{
			static const char Key = 0;
			if (Handle)
				objc_setAssociatedObject(reinterpret_cast<id>(Handle), &Key,
					reinterpret_cast<id>(^{ (void)Range; }), OBJC_ASSOCIATION_COPY_NONATOMIC);
			return NS::TransferPtr(Handle);
		}
	}

	auto FMetalPlacement::NewBuffer(uint32 Bytes) const -> NS::SharedPtr<MTL::Buffer>
	{
		return RetainRange(Page->Heap->newBuffer(Bytes, FMetalPrivateHeapPool::Options, Offset), shared_from_this());
	}

	auto FMetalPlacement::NewTexture(MTL::TextureDescriptor& Desc) const -> NS::SharedPtr<MTL::Texture>
	{
		return RetainRange(Page->Heap->newTexture(&Desc, Offset), shared_from_this());
	}

	auto FMetalPrivateHeapPool::Owns(const std::shared_ptr<FMetalPlacement>& Placement) const -> bool
	{
		std::lock_guard Lock(Mutex);
		return Placement && std::ranges::contains(Placements, Placement->Page);
	}

	void FMetalPrivateHeapPool::TrimEmptyPages(ETrim Mode)
	{
		auto Release = [&](auto& Page, bool bEmpty) {
			if (bEmpty && (Mode == ETrim::Pressure || Page.bIdle))
			{
				Stats.ArenaCapacityBytes -= Page.Heap->size();
				return true;
			}
			Page.bIdle = bEmpty;
			return false;
		};
		if (Mode != ETrim::Placement)
			std::erase_if(Pages, [&](auto& Page) { return Release(Page, !Page.Heap->usedSize()); });
		std::erase_if(Placements, [&](auto& Page) {
			return Release(*Page, std::ranges::all_of(Page->Ranges, [](const auto& Range) { return Range.expired(); }));
		});
	}

	void FMetalPrivateHeapPool::EndFrame()
	{
		std::lock_guard Lock(Mutex);
		// Placement leases are CPU-visible. Once a pool root retires, avoid
		// caching its empty page for two full automatic-heap scan periods.
		const bool bScanAll = ++Frames == 30;
		if (bScanAll) Frames = 0;
		if (!bScanAll && Placements.empty()) return;
		const FMetalAutoreleasePool Pool;
		TrimEmptyPages(bScanAll ? ETrim::All : ETrim::Placement);
	}

	auto FMetalPrivateHeapPool::NewHeap(MTL::HeapType Type, uint64 Size) -> NS::SharedPtr<MTL::Heap>
	{
		if (Size > Budget - Stats.ArenaCapacityBytes) TrimEmptyPages(ETrim::Pressure);
		const auto Available = Budget - Stats.ArenaCapacityBytes;
		if (Size > Available)
		{
			++Stats.ArenaOverflowCount;
			return {};
		}
		auto Desc = NS::TransferPtr(MTL::HeapDescriptor::alloc()->init());
		Desc->setType(Type);
		Desc->setResourceOptions(Options);
		Desc->setSize(Size);
		auto Heap = NS::TransferPtr(Device.newHeap(Desc.get()));
		if (!Heap || Heap->size() < Size || Heap->size() > Available)
		{
			++Stats.AllocationFailureCount;
			return {};
		}
		return Heap;
	}

	auto FMetalPrivateHeapPool::TryPlacement(MTL::SizeAndAlign Layout) -> std::shared_ptr<FMetalPlacement>
	{
		if (!Layout.size || !Layout.align) return {};
		std::lock_guard Lock(Mutex);
		auto Reserve = [&](const auto& Page, auto Position, uint64 Offset) {
			auto Range = std::make_shared<FMetalPlacement>(Page, Offset, Layout.size);
			Page->Ranges.insert(Position, Range);
			Page->bIdle = false;
			++Stats.AllocationCount;
			Stats.AllocationBytes += Layout.size;
			Stats.ArenaHighWaterBytes = std::max(Stats.ArenaHighWaterBytes, LiveBytes());
			return Range;
		};
		for (const auto& Page : Placements)
		{
			// Keeping only live intervals in offset order implicitly coalesces
			// adjacent holes, including alignment padding, on the next search.
			auto& Ranges = Page->Ranges;
			std::erase_if(Ranges, [](const auto& Range) { return Range.expired(); });
			uint64 Offset = 0;
			for (auto It = Ranges.begin(); ; ++It)
			{
				auto Next = It == Ranges.end() ? nullptr : It->lock();
				if (!Next && It != Ranges.end()) continue;
				const uint64 Limit = Next ? Next->Offset : Page->Heap->size();
				const uint64 Pad = (Layout.align - Offset % Layout.align) % Layout.align;
				if (Pad <= Limit - Offset && Layout.size <= Limit - Offset - Pad)
				{
					++Stats.ArenaReuseCount;
					return Reserve(Page, It, Offset + Pad);
				}
				if (!Next) break;
				Offset = Next->Offset + Next->Size;
			}
		}
		const auto Size = std::max<uint64>(Layout.size, std::min<uint64>(Budget, 256ull << 10));
		auto Page = std::make_shared<FMetalPlacementPage>();
		Page->Heap = NewHeap(MTL::HeapTypePlacement, Size);
		if (!Page->Heap) return {};
		Placements.push_back(Page);
		Stats.ArenaCapacityBytes += Page->Heap->size();
		return Reserve(Page, Page->Ranges.end(), 0);
	}

	FMetalPrivateHeapPool::~FMetalPrivateHeapPool()
	{
		const FMetalAutoreleasePool Pool;
		Pages.clear();
		Placements.clear();
	}

	auto FMetalPrivateHeapPool::IsPrivateBuffer(const FRHIBufferCreateDesc& Desc) -> bool
	{
		using E = EBufferUsageFlags;
		return !Desc.InitialData.Size && !EnumHasAnyFlags(Desc.Usage, E::AnyDynamic
			| E::CPUWriteDiscard | E::KeepCPUAccessible | E::Shared | E::ReservedResource | E::UniformBuffer);
	}

	auto FMetalPrivateHeapPool::LiveBytes() const -> uint64
	{
		uint64 Total = 0;
		for (const auto& Page : Pages) Total += Page.Heap->usedSize();
		for (const auto& Page : Placements)
			for (const auto& Weak : Page->Ranges)
				if (auto Range = Weak.lock()) Total += Range->Size;
		return Total;
	}

	auto FMetalPrivateHeapPool::Snapshot() const -> FRHIMemoryClassStatistics
	{
		std::lock_guard Lock(Mutex);
		auto Result = Stats;
		Result.ArenaLiveBytes = LiveBytes();
		return Result;
	}

	void FMetalPrivateHeapPool::ResetStatistics()
	{
		std::lock_guard Lock(Mutex);
		Stats = {.ArenaCapacityBytes = Stats.ArenaCapacityBytes, .ArenaHighWaterBytes = LiveBytes()};
	}

	template<class Resource, class Factory>
	auto FMetalPrivateHeapPool::TryAllocate(MTL::SizeAndAlign Layout, Factory Create) -> NS::SharedPtr<Resource>
	{
		std::lock_guard Lock(Mutex);
		if (!Layout.size || !Layout.align || Layout.size > PageBytes || Layout.align > PageBytes)
		{
			++Stats.ArenaOversizeCount;
			return {};
		}
		auto Allocate = [&](MTL::Heap* Page) {
			auto Handle = NS::TransferPtr(Create(Page));
			if (Handle)
			{
				++Stats.AllocationCount;
				Stats.AllocationBytes += Layout.size;
				Stats.ArenaHighWaterBytes = std::max(Stats.ArenaHighWaterBytes, LiveBytes());
			}
			return Handle;
		};
		for (auto& Page : Pages)
		{
			if (Page.Heap->maxAvailableSize(Layout.align) < Layout.size) continue;
			if (auto ResourceHandle = Allocate(Page.Heap.get()))
			{
				Page.bIdle = false;
				++Stats.ArenaReuseCount;
				return ResourceHandle;
			}
		}
		const uint64 Target = Layout.size <= (64u << 10) ? 64u << 10 : 1u << 20;
		auto Page = NewHeap(MTL::HeapTypeAutomatic, std::max<uint64>(Layout.size, std::min(Target, Budget)));
		if (!Page) return {};
		Pages.push_back({Page});
		if (auto Handle = Allocate(Page.get()))
		{
			Stats.ArenaCapacityBytes += Page->size();
			return Handle;
		}
		Pages.pop_back();
		++Stats.AllocationFailureCount;
		return {};
	}

	auto FMetalPrivateHeapPool::TryTexture(MTL::TextureDescriptor& Desc) -> NS::SharedPtr<MTL::Texture>
	{
		if (Desc.storageMode() != MTL::StorageModePrivate) return {};
		Desc.setHazardTrackingMode(MTL::HazardTrackingModeTracked);
		return TryAllocate<MTL::Texture>(Device.heapTextureSizeAndAlign(&Desc),
			[&](MTL::Heap* Heap) { return Heap->newTexture(&Desc); });
	}

	auto FMetalPrivateHeapPool::TryBuffer(uint32 Bytes) -> NS::SharedPtr<MTL::Buffer>
	{
		return TryAllocate<MTL::Buffer>(Device.heapBufferSizeAndAlign(Bytes, Options),
			[&](MTL::Heap* Heap) { return Heap->newBuffer(Bytes, Options); });
	}
}
