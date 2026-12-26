#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	struct FMetalPlacementPage;

	// All handles in an alias chain hold one lease. Native views and commands
	// may keep the lease alive beyond the last RHI wrapper or even the pool.
	struct FMetalPlacement final : std::enable_shared_from_this<FMetalPlacement>
	{
	public:
		FMetalPlacement(std::shared_ptr<FMetalPlacementPage> InPage, uint64 InOffset, uint64 InSize);
		~FMetalPlacement();
		FMetalPlacement(const FMetalPlacement&) = delete;
		auto operator=(const FMetalPlacement&) -> FMetalPlacement& = delete;
		auto NewBuffer(uint32 Bytes) const -> NS::SharedPtr<MTL::Buffer>;
		auto NewTexture(MTL::TextureDescriptor& Desc) const -> NS::SharedPtr<MTL::Texture>;
		const uint64 Offset;
		const uint64 Size;
	private:
		friend class FMetalPrivateHeapPool;
		std::shared_ptr<FMetalPlacementPage> Page;
	};

	// Automatic heaps own free-space tracking. Native resource references held
	// by views and completion payloads prevent reclamation without CPU fences.
	class FMetalPrivateHeapPool final
	{
	public:
		static constexpr uint64 PageBytes = 4ull << 20;
		explicit FMetalPrivateHeapPool(MTL::Device& InDevice, uint64 InBudget = 32ull << 20)
			: Device(InDevice), Budget(InBudget) {}
		~FMetalPrivateHeapPool();
		auto TryPlacement(MTL::SizeAndAlign Layout) -> std::shared_ptr<FMetalPlacement>;
		auto Owns(const std::shared_ptr<FMetalPlacement>& Placement) const -> bool;
		void EndFrame();
		auto TryTexture(MTL::TextureDescriptor& Desc) -> NS::SharedPtr<MTL::Texture>;
		auto TryBuffer(uint32 Bytes) -> NS::SharedPtr<MTL::Buffer>;
		auto Snapshot() const -> FRHIMemoryClassStatistics;
		void ResetStatistics();
		static auto IsPrivateBuffer(const FRHIBufferCreateDesc& Desc) -> bool;
		static constexpr auto Options = MTL::ResourceOptions(MTL::ResourceStorageModePrivate
			| MTL::ResourceHazardTrackingModeTracked);
	private:
		template<class Resource, class Factory>
		auto TryAllocate(MTL::SizeAndAlign Layout, Factory Create) -> NS::SharedPtr<Resource>;
		auto LiveBytes() const -> uint64;
		MTL::Device& Device;
		const uint64 Budget;
		auto NewHeap(MTL::HeapType Type, uint64 Size) -> NS::SharedPtr<MTL::Heap>;
		enum class ETrim { Placement, All, Pressure };
		void TrimEmptyPages(ETrim Mode);
		struct FAutomaticPage
		{
			NS::SharedPtr<MTL::Heap> Heap;
			bool bIdle = false;
		};
		uint32 Frames = 0;
		std::vector<std::shared_ptr<FMetalPlacementPage>> Placements;
		mutable std::mutex Mutex;
		std::vector<FAutomaticPage> Pages;
		FRHIMemoryClassStatistics Stats;
	};
}
