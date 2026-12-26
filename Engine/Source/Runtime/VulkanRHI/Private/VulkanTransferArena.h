#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "RHICompletion.h"
#include "VulkanDiagnostics.h"
#include "VulkanRHIAPI.h"

namespace Durin::VulkanRHI
{
	class FVulkanBuffer;
	class FVulkanDevice;
	class FVulkanTransferArena;

	struct FVulkanTransferArenaConfig
	{
		EVulkanAllocationClassCandidate AllocationClass =
			EVulkanAllocationClassCandidate::TransferUpload;
		uint64 PageSize = 0;
		// Transfer uploads may burst above this cache size. Other arenas enforce it.
		uint32 MaxPageCount = 0;
		const char* DebugName = nullptr;
		// Dynamic binding pools include normal and oversize pages in this hard cap.
		uint64 MaxCapacity = 0;
		EBufferUsageFlags BindingUsage = EBufferUsageFlags::None;
		// Optional idle budget for exact-size transfer uploads, independent of in-flight bursts.
		uint64 MaxCachedUploadBytes = 0;
	};

	// A mapped buffer interval reserved for one queue submission.
	class VULKANRHI_API FVulkanTransferRange
	{
	public:
		FVulkanTransferRange() = default;
		FVulkanTransferRange(FVulkanTransferRange&& Other) noexcept;
		auto operator=(FVulkanTransferRange&& Other) noexcept
			-> FVulkanTransferRange&;
		~FVulkanTransferRange();

		FVulkanTransferRange(const FVulkanTransferRange&) = delete;
		auto operator=(const FVulkanTransferRange&)
			-> FVulkanTransferRange& = delete;

		auto IsValid() const -> bool { return Buffer != nullptr; }
		explicit operator bool() const { return IsValid(); }
		auto GetBuffer() const -> FVulkanBuffer* { return Buffer; }
		auto GetOffset() const -> uint64 { return Offset; }
		auto GetSize() const -> uint64 { return Size; }
		auto GetSyncPoint() const -> const FRHIGPUSyncPointRef& { return SyncPoint; }
		auto GetAllocationOwner() const -> const std::shared_ptr<void>& { return AllocationOwner; }
		auto GetMappedPointer() const -> std::byte*;
		auto Flush() const -> void;
		auto Invalidate() const -> void;
		auto Retire() -> void;

	private:
		friend class FVulkanTransferArena;

		FVulkanTransferArena* Owner = nullptr;
		void* Page = nullptr;
		FVulkanBuffer* Buffer = nullptr;
		uint64 Offset = 0;
		uint64 Size = 0;
		FRHIGPUSyncPointRef SyncPoint;
		std::shared_ptr<void> AllocationOwner;
		bool bOversize = false;
	};

	// Owns mapped pages; range reuse follows CPU and payload lease release.
	class VULKANRHI_API FVulkanTransferArena
	{
	public:
		FVulkanTransferArena(FVulkanDevice& InDevice,
			FVulkanTransferArenaConfig InConfig);
		~FVulkanTransferArena();
		FVulkanTransferArena(const FVulkanTransferArena&) = delete;
		auto operator=(const FVulkanTransferArena&)
			-> FVulkanTransferArena& = delete;

		auto Acquire(uint64 Size, uint64 Alignment,
			const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange;
		auto AcquireSynchronousReadback(uint64 Size, uint64 Alignment,
			const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange;
		auto ReclaimCompleted() -> void;
		auto GetConfig() const -> const FVulkanTransferArenaConfig&
		{
			return Config;
		}
		auto GetPageCount() const -> uint32;
		auto GetCapacity() const -> uint64;

	private:
		friend class FVulkanTransferRange;
		struct FFreeRange
		{
			uint64 Offset = 0;
			uint64 Size = 0;
		};
		struct FRetiredRange
		{
			uint64 Offset = 0;
			uint64 Size = 0;
			std::weak_ptr<void> AllocationOwner;
		};
		struct FPage
		{
			TRefCountPtr<FVulkanBuffer> Buffer;
			FRHIQueueId Queue;
			uint64 Size = 0;
			bool bOversize = false;
			bool bHasServedAllocation = false;
			uint64 FreeFrame = 0;
			std::vector<FFreeRange> FreeRanges;
			std::vector<FRetiredRange> RetiredRanges;

			bool IsFree() const
			{
				return RetiredRanges.empty() && FreeRanges.size() == 1 && FreeRanges.front().Size == Size;
			}
		};
		auto ReclaimRanges() -> void;
		auto TrimCachedUploads() -> void;
		auto AllocateDedicatedRange(uint64 Size, uint64 Alignment,
			const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange;
		auto CreatePage(uint64 Size, bool bOversize, FRHIQueueId Queue) -> FPage*;
		auto TryAllocateFromPage(FPage& Page, uint64 Size, uint64 Alignment,
			const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange;
		auto Cancel(FVulkanTransferRange& Range) -> void;
		auto Retire(FVulkanTransferRange& Range) -> void;
		auto InsertFreeRange(FPage& Page, FFreeRange Range) -> void;
		auto DestroyPage(FPage& Page) -> void;

		FVulkanDevice& Device;
		FVulkanTransferArenaConfig Config;
		std::vector<std::unique_ptr<FPage>> Pages;
		std::vector<std::unique_ptr<FPage>> OversizePages;
		// Oldest completion first. Only whole pages without outstanding leases enter this list.
		std::vector<std::unique_ptr<FPage>> CachedUploads;
		uint64 CachedUploadBytes = 0;
		uint64 FrameNumber = 0;
	};
}
