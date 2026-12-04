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
		friend class FRDGBuilderTestAccessor;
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
		// Exported allocations must leave the reusable pool before Allocate returns.
		// Their counted references own them thereafter; no implicit pool return.
		bool bExtracted = false;
		std::shared_ptr<const FRDGAllocationRetirement> Retirement;
		// Immediate predecessor sharing compatible backing, proven by submission reachability.
		// Unsupported allocators may allocate independent storage instead.
		uint32 AliasSourceId = UINT32_MAX;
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
	};

	// Owns one complete candidate allocation result until graph execution retires.
	class RENDERCORE_API FRDGAllocatedResources final
	{
	public:
		auto SetTexture(uint32 ResourceId, FTextureRHIRef Texture,
			uint64 AllocationId = 0,
			std::string_view Disposition = "allocated", uint32 AliasSourceId = UINT32_MAX,
			std::shared_ptr<FRHITextureViewCache> Views = {}) -> bool;
		auto SetBuffer(uint32 ResourceId, FBufferRHIRef Buffer,
			uint64 AllocationId = 0,
			std::string_view Disposition = "allocated", uint32 AliasSourceId = UINT32_MAX) -> bool;
		auto SetStatistics(const FRDGAllocationStatistics& InStatistics) -> void
		{
			Statistics = InStatistics;
		}

	private:
		friend class FRDGBuilder;
		explicit FRDGAllocatedResources(uint32 Count);
		std::vector<FTextureRHIRef> Textures;
		std::vector<std::shared_ptr<FRHITextureViewCache>> TextureViews;
		std::vector<FBufferRHIRef> Buffers;
		std::vector<uint64> AllocationIds;
		std::vector<uint32> AliasSources;
		std::vector<std::string> AllocationDispositions;
		FRDGAllocationStatistics Statistics;
	};

	// Allocates all retained requests. Extracted resources leave reusable ownership.
	// Other allocations are borrowed for one ordered Execute.
	// Reuse requires ordered GPU uses on the same RHI timeline, or explicit GPU
	// completion/synchronization across timelines. CPU return is not GPU completion.
	class RENDERCORE_API FRDGAllocator
	{
	public:
		virtual ~FRDGAllocator() = default;
		// Opt in only when reuse accounts for all prior GPU queue uses.
		virtual auto SupportsAsyncCompute() const -> bool { return false; }
		virtual auto Allocate(std::span<const FRDGAllocationRequest> Requests,
			FRDGAllocatedResources& OutResources)
			-> void = 0;
	};
} // namespace Durin
