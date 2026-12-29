#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGDefinitions.h"
#include "RHICompletion.h"

namespace Durin
{
	// A successful terminal graph join proves completion of every using queue.
	// Unpublished, canceled and failed recordings never authorize pool reuse.
	class FRDGAllocationRetirement final
	{
	public:
		auto IsReusable() const -> bool { return Completion.GetState() == ERHIGPUSubmissionState::Complete; }
	private:
		friend class FRDGBuilder;
		FRHIGPUSyncPointRef Completion;
	};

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

	// The graph pins native references through CPU recording, independently of pool reuse.
	struct FRDGResourceBacking final
	{
		FTextureRHIRef Texture;
		FBufferRHIRef Buffer;
		std::shared_ptr<FRHITextureViewCache> TextureViews;
		std::vector<TRefCountPtr<FRHIView>> BufferViews;
		uint64 PhysicalAllocationId = 0;
		std::string AllocationDisposition;
		// The allocator can return this fixed backing to its descriptor pool.
		bool bPooled = false;
	};

	// Reuse requires ordered GPU uses on the same RHI timeline, or explicit GPU
	// completion/synchronization across timelines. CPU return is not GPU completion.
	class RENDERCORE_API FRDGResourceAllocator
	{
	public:
		virtual ~FRDGResourceAllocator() = default;
		// Opt in only when reuse accounts for all prior GPU queue uses and
		// every buffer backing (including uniforms and aliases) supports queue handoffs.
		virtual auto SupportsAsyncCompute() const -> bool { return false; }
		// Protect storage until the supplied retirement completes, even after Release.
		virtual auto Acquire(const FRDGAllocationRequest& Request,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> void = 0;
		// A null source offers a new transient allocation. Return false with no borrow
		// to use ordinary storage instead. Accepting commits the allocator to create
		// distinct native objects sharing that storage when given a source.
		virtual auto TryAcquireTransient(const FRDGAllocationRequest&, const FRDGResourceBacking*,
			std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking&) -> bool { return false; }
		// Ends the logical pool borrow in graph order. Existing recorders may still
		// read the backing. Extracted resources have already left the pool.
		virtual auto Release(const FRDGAllocationRequest&, const FRDGResourceBacking&) -> void {}
	};
} // namespace Durin
