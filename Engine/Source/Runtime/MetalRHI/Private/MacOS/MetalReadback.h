#pragma once

#include "CoreMinimal.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	class FMetalSharedBuffers;
	class FRHITexture;
	class FMetalReadbackPool;

	// Texture staging is dedicated. Only buffer copies carry a pool reservation.
	class FMetalReadbackLease final
	{
	public:
		FMetalReadbackLease(NS::SharedPtr<MTL::Buffer> InBuffer, uint64 InBytes)
			: Buffer(std::move(InBuffer)), Bytes(InBytes) {}
		FMetalReadbackLease(FMetalReadbackLease&&) noexcept = default;
		~FMetalReadbackLease();
		auto GetHandle() const -> MTL::Buffer* { return Buffer.get(); }
		auto GetSize() const -> uint64 { return Bytes; }
		auto CopyTo(FByteBuffer& OutData) const -> bool;
		void Discard() { bReusable = false; }

	private:
		friend class FMetalReadbackPool;
		NS::SharedPtr<MTL::Buffer> Buffer;
		uint64 Bytes;
		std::shared_ptr<FMetalReadbackPool> Pool;
		bool bReusable = true;
	};

	class FMetalReadbackPool final : public std::enable_shared_from_this<FMetalReadbackPool>
	{
	public:
		explicit FMetalReadbackPool(std::shared_ptr<FMetalSharedBuffers> InBuffers) : Buffers(std::move(InBuffers)) {}
		~FMetalReadbackPool();
		auto TryAcquire(uint64 Bytes) -> std::optional<FMetalReadbackLease>;

	private:
		friend class FMetalReadbackLease;
		void Return(FMetalReadbackLease& Lease);
		std::shared_ptr<FMetalSharedBuffers> Buffers;
		std::mutex Mutex;
		std::vector<NS::SharedPtr<MTL::Buffer>> Cached;
		uint64 CachedBytes = 0;
		uint64 PendingBytes = 0;
		uint32 PendingCount = 0;
	};

	struct FMetalTextureReadback
	{
		static auto Prepare(const FMetalSharedBuffers& Buffers, FRHITexture* Texture, uint32 Mip, uint32 Slice)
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
