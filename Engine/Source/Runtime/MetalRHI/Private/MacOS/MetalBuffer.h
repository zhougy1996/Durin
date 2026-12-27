#pragma once

#include "CoreMinimal.h"
#include "MetalAutoreleasePool.h"
#include "MetalDiagnostics.h"
#include "RHIResources.h"

#include <Metal/Metal.hpp>

namespace Durin
{
	struct FMetalPlacement;

	// CPU-visible staging and uniform versions never enter a private heap.
	class FMetalSharedBuffers final
	{
	public:
		FMetalSharedBuffers(MTL::Device* InDevice, std::shared_ptr<FMetalDiagnostics> InDiagnostics)
			: Device(NS::RetainPtr(InDevice)), Diagnostics(std::move(InDiagnostics)) {}
		auto Allocate(ERHIMemoryAllocationClass Intent, uint64 Bytes, const void* Data = nullptr) const
			-> NS::SharedPtr<MTL::Buffer>;
	private:
		NS::SharedPtr<MTL::Device> Device;
		std::shared_ptr<FMetalDiagnostics> Diagnostics;
	};

	// Immutable native parameter data. Slots borrow the handle from a captured version.
	struct FMetalUniformAllocation
	{
		NS::SharedPtr<MTL::Buffer> Handle;
		std::vector<TRefCountPtr<FRHIResource>> References;
		~FMetalUniformAllocation()
		{
			const FMetalAutoreleasePool Pool;
			Handle.reset();
		}
	};

	using FMetalUniformAllocations = std::vector<std::shared_ptr<FMetalUniformAllocation>>;

	// Only ordered RHI execution replaces or captures the current version.
	class FMetalUniformBuffer final : public FRHIUniformBuffer
	{
	public:
		FMetalUniformBuffer(std::shared_ptr<FMetalSharedBuffers> InBuffers, const FRHIUniformBufferLayout& Layout,
			ERHIBufferLifetimeUsage Usage, FByteView Data, std::span<FRHIResource* const> References);
		auto UpdateContents(FByteView Data, std::span<FRHIResource* const> References) -> void override;
		auto GetAllocation() const -> const std::shared_ptr<FMetalUniformAllocation>& { return Allocation; }
		void RetainAllocation(FMetalUniformAllocations& Owners)
		{
			// The index is only a hint. Another submission or version can occupy the same slot.
			if (LastCaptureIndex < Owners.size() && Owners[LastCaptureIndex] == Allocation) return;
			LastCaptureIndex = Owners.size();
			Owners.push_back(Allocation);
		}
	private:
		auto Allocate(FByteView Data, std::span<FRHIResource* const> References) -> void;
		std::shared_ptr<FMetalSharedBuffers> Buffers;
		std::shared_ptr<FMetalUniformAllocation> Allocation;
		size_t LastCaptureIndex = 0;
	};

	class FMetalBuffer final : public FRHIBuffer
	{
	public:
		FMetalBuffer(const FRHIBufferCreateDesc& Desc, NS::SharedPtr<MTL::Buffer> InBuffer,
			std::shared_ptr<FMetalPlacement> InPlacement = {});
		~FMetalBuffer() override
		{
			const FMetalAutoreleasePool Pool;
			Buffer.reset();
		}

		auto GetPlacement() const -> const std::shared_ptr<FMetalPlacement>& { return Placement; }
		// Borrowed from the wrapper held by replay storage.
		auto GetHandle() const -> MTL::Buffer* { return Buffer.get(); }

	private:
		NS::SharedPtr<MTL::Buffer> Buffer;
		std::shared_ptr<FMetalPlacement> Placement;
	};
}
