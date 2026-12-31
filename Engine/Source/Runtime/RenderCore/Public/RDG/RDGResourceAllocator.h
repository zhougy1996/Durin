#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGDefinitions.h"

namespace Durin
{
	// Describes one retained graph-created resource for execution allocation.
	// Diagnostic names are deliberately absent from allocation identity.
	struct FRDGAllocationRequest final
	{
		uint32 ResourceId = 0;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		FRHITextureDesc TextureDesc;
		FRHIBufferDesc BufferDesc;
		uint32 ObservationTag = 0;
		// Exported allocations must leave the reusable pool when acquired.
		// Their counted references own them thereafter; no implicit pool return.
		bool bExtracted = false;
	};

	enum class ERDGAllocationType : uint8 { Standalone, Pooled, Alias, AliasTail };

	// Scratch input / output in acquire order. Graphics boundaries are inclusive,
	// with zero for the preamble and UINT32_MAX for the epilogue.
	struct FRDGAllocation final
	{
		FRDGAllocationRequest Request;
		uint32 Begin = 0;
		uint32 End = UINT32_MAX;
		bool bAsync = false;
		bool bDiscardAtEnd = false;

		FTextureRHIRef Texture;
		FBufferRHIRef Buffer;
		std::shared_ptr<FRHITextureViewCache> TextureViews;
		ERDGAllocationType Type = ERDGAllocationType::Standalone;
		uint32 Previous = UINT32_MAX; // Index in this span, for alias handoff only.
		uint64 PhysicalAllocationId = 0;
		const char* AllocationDisposition = "allocated"; // Static diagnostic label.

		bool IsTransient() const { return Type == ERDGAllocationType::Alias || Type == ERDGAllocationType::AliasTail; }
	};

	// Keeps pool entries reserved against other graphs until recording finishes.
	// GPU lifetime is owned by RHI. Allocators without a pool can return null.
	struct FRDGAllocationScope
	{
		virtual ~FRDGAllocationScope() = default;
	};

	class RENDERCORE_API FRDGResourceAllocator
	{
	public:
		virtual ~FRDGResourceAllocator() = default;
		virtual auto SupportsAsyncCompute() const -> bool { return false; }
		// Choose compatible storage only when the previous End precedes Begin.
		// Alias only discardable allocations. Extracted resources leave the pool.
		// The returned scope must not retain references into this temporary span.
		virtual auto AllocateResources(std::span<FRDGAllocation> Allocations) -> std::unique_ptr<FRDGAllocationScope> = 0;
	};
} // namespace Durin
