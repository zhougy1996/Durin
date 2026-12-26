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
		// A serial alias candidate that falls back to an ordinary backing
		// can use queue order. Multi-queue borrows always need the join.
		auto IsAliasOnly() const -> bool { return bAliasOnly; }
		auto IsReusable() const -> bool { return Completion.GetState() == ERHIGPUSubmissionState::Complete; }
	private:
		friend class FRDGBuilder;
		friend class FRDGBuilderTestAccessor;
		bool bAliasOnly = false;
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
		uint32 FirstPass = 0;
		uint32 LastPass = 0;
		uint32 ObservationTag = 0;
		// Exported allocations must leave the reusable pool when acquired.
		// Their counted references own them thereafter; no implicit pool return.
		bool bExtracted = false;
		// Immediate predecessor sharing compatible backing, proven by submission reachability.
		// Unsupported allocators may allocate independent storage instead.
		uint32 AliasSourceId = UINT32_MAX;
		bool bHasAliasSuccessor = false;
		// This ordinary request replaces a candidate placement chain.
		bool bPooledChainRoot = false;
	};

	struct FRDGAllocationStatistics final
	{
		uint32 ActiveResources = 0;
		uint32 RetainedResources = 0;
		uint64 ActiveBytes = 0;
		uint64 RetainedBytes = 0;
		uint64 PeakActiveBytes = 0;
		uint64 ReuseHits = 0;
		uint64 ReuseMisses = 0;
		uint64 Evictions = 0;
		uint32 UniformBuffersCreated = 0;
		uint32 TextureViewsPrepared = 0;
	};

	// The graph pins native references through CPU recording, independently of pool reuse.
	struct FRDGResourceBacking final
	{
		FTextureRHIRef Texture;
		FBufferRHIRef Buffer;
		std::shared_ptr<FRHITextureViewCache> TextureViews;
		std::vector<TRefCountPtr<FRHIView>> BufferViews;
		uint64 PhysicalAllocationId = 0;
		uint32 AliasSourceId = UINT32_MAX;
		std::string AllocationDisposition;
		// The root needs an acquire barrier when the allocator enables native aliasing.
		bool bAliasRoot = false;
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
		// Called before extending lifetimes on a single submission queue. The
		// complete, ordered chain has compatible storage and disjoint GPU uses.
		// A preference is advisory: ordinary acquisition may still miss.
		virtual auto PrefersOrderedPoolReuse(std::span<const FRDGAllocationRequest* const>) const -> bool { return false; }
		// Async executions share one retirement proof across all pool borrows.
		// A serial graph with native submissions supplies it for alias roots only.
		virtual auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* AliasSource,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void = 0;
		// Ends the logical pool borrow in graph order. Existing recorders may still
		// read the backing. Extracted resources have already left the pool.
		virtual auto Release(const FRDGAllocationRequest&, const FRDGResourceBacking&) -> void {}
	};
} // namespace Durin
