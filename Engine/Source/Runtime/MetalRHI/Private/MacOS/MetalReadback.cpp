#include "MetalReadback.h"
#include "MetalAutoreleasePool.h"
#include "MetalBuffer.h"
#include "MetalDeviceProfile.h"
#include "MetalTexture.h"
#include "Backend/RHICreation.h"
#include "PixelFormat.h"

namespace Durin
{
	namespace
	{
		constexpr uint32 MaxPendingCount = 8;
		constexpr uint64 MaxPendingBytes = 64ull * 1024 * 1024;
		constexpr uint64 MaxCachedBytes = 16ull * 1024 * 1024;

		auto AllocateReadback(const FMetalSharedBuffers& Buffers, uint64 Bytes) -> NS::SharedPtr<MTL::Buffer>
		{
			auto Buffer = Buffers.Allocate(ERHIMemoryAllocationClass::TransferReadback, Bytes);
			if (!Buffer) RHITerminateOnFailure("Metal readback", "native buffer allocation failed");
			return Buffer;
		}
	}

	FMetalReadbackLease::~FMetalReadbackLease()
	{
		if (Pool) Pool->Return(*this);
	}

	auto FMetalReadbackLease::Resolve(MTL::CommandBufferStatus Status, FByteBuffer& OutData) -> bool
	{
		const auto* Data = Status == MTL::CommandBufferStatusCompleted
			? static_cast<const std::byte*>(Buffer->contents()) : nullptr;
		if (!Data)
		{
			bReusable = false;
			return false;
		}
		OutData.assign(Data, Data + Bytes);
		return true;
	}

	FMetalReadbackPool::~FMetalReadbackPool()
	{
		const FMetalAutoreleasePool Pool;
		for (auto& Slot : Cached) Slot.Buffer.reset();
	}

	// Called with Mutex held. A large cached texture must never inflate a
	// later buffer reservation. Exact matches can serve either source.
	auto FMetalReadbackPool::TakeCached(uint64 Bytes, uint64 MaxCapacity) -> NS::SharedPtr<MTL::Buffer>
	{
		for (auto& Slot : Cached)
		{
			if (!Slot.Buffer) continue;
			const uint64 Capacity = Slot.Buffer->length();
			if (Capacity == Bytes || (!Slot.bTexture && Capacity > Bytes && Capacity <= MaxCapacity))
			{
				CachedBytes -= Capacity;
				return std::move(Slot.Buffer);
			}
		}
		return {};
	}

	auto FMetalReadbackPool::TryAcquireBuffer(uint64 Bytes) -> std::optional<FMetalReadbackLease>
	{
		std::unique_lock Lock(Mutex);
		const uint64 Available = MaxPendingBytes - PendingBytes;
		if (!Bytes || PendingCount >= MaxPendingCount || Bytes > Available) return std::nullopt;

		FMetalReadbackLease Lease(shared_from_this(), Bytes);
		Lease.Buffer = TakeCached(Bytes, Available);
		Lease.ReservedBytes = Lease.Buffer ? Lease.Buffer->length() : Bytes;
		++PendingCount;
		PendingBytes += Lease.ReservedBytes;
		Lock.unlock();
		if (!Lease.Buffer) Lease.Buffer = AllocateReadback(*Buffers, Bytes);
		return Lease;
	}

	auto FMetalReadbackPool::AcquireTexture(uint64 Bytes) -> FMetalReadbackLease
	{
		FMetalReadbackLease Lease(shared_from_this(), Bytes);
		{
			std::lock_guard Lock(Mutex);
			Lease.Buffer = TakeCached(Bytes, Bytes);
		}
		if (!Lease.Buffer) Lease.Buffer = AllocateReadback(*Buffers, Bytes);
		return Lease;
	}

	void FMetalReadbackPool::Return(FMetalReadbackLease& Lease)
	{
		std::lock_guard Lock(Mutex);
		if (Lease.ReservedBytes)
		{
			--PendingCount;
			PendingBytes -= Lease.ReservedBytes;
		}
		const uint64 Capacity = Lease.Buffer->length();
		if (!Lease.bReusable || Capacity > MaxCachedBytes - CachedBytes) return;
		for (auto& Slot : Cached)
		{
			if (Slot.Buffer) continue;
			CachedBytes += Capacity;
			Slot.Buffer = std::move(Lease.Buffer);
			Slot.bTexture = Lease.ReservedBytes == 0;
			break;
		}
	}

	auto FMetalTextureReadback::Prepare(FMetalReadbackPool& Pool, FRHITexture* Texture, uint32 Mip, uint32 Slice)
		-> std::optional<FMetalTextureReadback>
	{
		if (!Texture || Mip >= Texture->GetNumMips() || Slice >= Texture->GetArraySize()
			|| (Texture->GetDimension() != ETextureDimension::Texture2D
				&& Texture->GetDimension() != ETextureDimension::Texture2DArray
				&& Texture->GetDimension() != ETextureDimension::TextureCube
				&& Texture->GetDimension() != ETextureDimension::TextureCubeArray)
			|| ToMetalPixelFormat(Texture->GetFormat()) == MTL::PixelFormatInvalid
			|| !EnumHasAnyFlags(Texture->GetFlags(), ETextureCreateFlags::CPUReadback))
			return std::nullopt;

		const uint32 Width = std::max(1u, Texture->GetSizeX() >> Mip);
		const uint32 Height = std::max(1u, Texture->GetSizeY() >> Mip);
		const auto Layout = GetPixelFormatLayout(Texture->GetFormat(), Width, Height);
		return FMetalTextureReadback{static_cast<FMetalTexture*>(Texture)->GetHandle(), Mip, Slice,
			MTL::Size::Make(Width, Height, 1), Layout.RowPitch, Pool.AcquireTexture(Layout.DataSize)};
	}

	void FMetalTextureReadback::Encode(MTL::BlitCommandEncoder& Encoder) const
	{
		Encoder.copyFromTexture(Source, Slice, Mip, MTL::Origin::Make(0, 0, 0), Extent,
			Staging.GetHandle(), 0, RowPitch, Staging.GetSize());
	}
}
