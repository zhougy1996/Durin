#pragma once

#include "CoreMinimal.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	class FMetalSharedBuffers;
	class FRHITexture;
	class FMetalReadbackPool;

	// Both sources recycle staging. Only buffer copies reserve in-flight capacity.
	class FMetalReadbackLease final
	{
	public:
		FMetalReadbackLease(FMetalReadbackLease&&) noexcept = default;
		~FMetalReadbackLease();
		auto GetHandle() const -> MTL::Buffer* { return Buffer.get(); }
		auto GetSize() const -> uint64 { return Bytes; }
		auto Resolve(MTL::CommandBufferStatus Status, FByteBuffer& OutData) -> bool;

	private:
		friend class FMetalReadbackPool;
		FMetalReadbackLease(std::shared_ptr<FMetalReadbackPool> InPool, uint64 InBytes)
			: Bytes(InBytes), Pool(std::move(InPool)) {}
		NS::SharedPtr<MTL::Buffer> Buffer;
		uint64 Bytes;
		std::shared_ptr<FMetalReadbackPool> Pool;
		uint64 ReservedBytes = 0;
		bool bReusable = true;
	};

	class FMetalReadbackPool final : public std::enable_shared_from_this<FMetalReadbackPool>
	{
	public:
		explicit FMetalReadbackPool(std::shared_ptr<FMetalSharedBuffers> InBuffers) : Buffers(std::move(InBuffers)) {}
		~FMetalReadbackPool();
		auto TryAcquireBuffer(uint64 Bytes) -> std::optional<FMetalReadbackLease>;
		auto AcquireTexture(uint64 Bytes) -> FMetalReadbackLease;

	private:
		friend class FMetalReadbackLease;
		struct FCached
		{
			NS::SharedPtr<MTL::Buffer> Buffer;
			bool bTexture = false;
		};
		auto TakeCached(uint64 Bytes, uint64 MaxCapacity) -> NS::SharedPtr<MTL::Buffer>;
		void Return(FMetalReadbackLease& Lease);
		std::shared_ptr<FMetalSharedBuffers> Buffers;
		std::mutex Mutex;
		std::array<FCached, 8> Cached;
		uint64 CachedBytes = 0;
		uint64 PendingBytes = 0;
		uint32 PendingCount = 0;
	};

	struct FMetalTextureReadback
	{
		static auto Prepare(FMetalReadbackPool& Pool, FRHITexture* Texture, uint32 Mip, uint32 Slice)
			-> std::optional<FMetalTextureReadback>;
		void Encode(MTL::BlitCommandEncoder& Encoder) const;

		MTL::Texture* Source;
		uint32 Mip;
		uint32 Slice;
		MTL::Size Extent;
		uint64 RowPitch;
		FMetalReadbackLease Staging;
	};
}
