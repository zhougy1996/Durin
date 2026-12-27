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
		constexpr size_t MaxCachedCount = 8;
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

	auto FMetalReadbackLease::CopyTo(FByteBuffer& OutData) const -> bool
	{
		const auto* Data = static_cast<const std::byte*>(Buffer->contents());
		if (!Data) return false;
		OutData.assign(Data, Data + Bytes);
		return true;
	}

	FMetalReadbackPool::~FMetalReadbackPool()
	{
		const FMetalAutoreleasePool Pool;
		Cached.clear();
	}

	auto FMetalReadbackPool::TryAcquire(uint64 Bytes)
		-> std::optional<FMetalReadbackLease>
	{
		std::lock_guard Lock(Mutex);
		const uint64 Available = MaxPendingBytes - PendingBytes;
		if (!Bytes || PendingCount >= MaxPendingCount || Bytes > Available) return std::nullopt;

		// Charge native capacity even when the caller needs only a prefix.
		const auto Reusable = std::ranges::find_if(Cached, [=](const auto& Buffer) {
			return Buffer->length() >= Bytes && Buffer->length() <= Available;
		});
		NS::SharedPtr<MTL::Buffer> Buffer;
		if (Reusable != Cached.end())
		{
			Buffer = std::move(*Reusable);
			Cached.erase(Reusable);
			CachedBytes -= Buffer->length();
		}
		else Buffer = AllocateReadback(*Buffers, Bytes);

		FMetalReadbackLease Lease(std::move(Buffer), Bytes);
		Lease.Pool = shared_from_this();
		++PendingCount;
		PendingBytes += Lease.GetHandle()->length();
		return Lease;
	}

	void FMetalReadbackPool::Return(FMetalReadbackLease& Lease)
	{
		std::lock_guard Lock(Mutex);
		const uint64 Capacity = Lease.GetHandle()->length();
		--PendingCount;
		PendingBytes -= Capacity;
		if (Lease.bReusable && Cached.size() < MaxCachedCount && Capacity <= MaxCachedBytes - CachedBytes)
		{
			CachedBytes += Capacity;
			Cached.push_back(std::move(Lease.Buffer));
		}
	}

	auto FMetalTextureReadback::Prepare(const FMetalSharedBuffers& Buffers, FRHITexture* Texture, uint32 Mip, uint32 Slice)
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
			MTL::Size::Make(Width, Height, 1), Layout.RowPitch, {AllocateReadback(Buffers, Layout.DataSize), Layout.DataSize}};
	}

	void FMetalTextureReadback::Encode(MTL::BlitCommandEncoder& Encoder) const
	{
		Encoder.copyFromTexture(Source, Slice, Mip, MTL::Origin::Make(0, 0, 0), Extent,
			Staging.GetHandle(), 0, RowPitch, Staging.GetSize());
	}
}
