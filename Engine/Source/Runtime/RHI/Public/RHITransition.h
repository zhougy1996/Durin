#pragma once

#include "CoreMinimal.h"

#include "Containers/InlineAllocator.h"
#include "RHIAccess.h"
#include "RHIAPI.h"
#include "RHIFwd.h"
#include "RHIDefinitions.h"

namespace Durin
{
	class FRHIViewableResource;
	namespace RHIValidation { enum class EAccessCheck : uint8 { Exact, Binding, Publication, Rename }; }
	// A whole buffer or a texture subresource range.
	struct FRHIResourceRange
	{
		FRHIBuffer* Buffer = nullptr;
		FRHITexture* Texture = nullptr;
		FRHITextureSubresourceRange Range{};

		FRHIResourceRange(FRHIBuffer* InBuffer) : Buffer(InBuffer) {}
		FRHIResourceRange(FRHITexture* InTexture, FRHITextureSubresourceRange InRange)
			: Texture(InTexture), Range(InRange) {}

		RHI_API auto GetResource() const -> FRHIViewableResource*;
		RHI_API bool IsWholeResource() const;
		RHI_API bool Overlaps(const FRHIResourceRange& Other) const;
		auto operator==(const FRHIResourceRange&) const -> bool = default;
	};

	struct FRHITrackedAccess
	{
		ERHIAccess Access = ERHIAccess::None;
		ERHIPipeline Pipelines = ERHIPipeline::None;
	};

	struct FRHITrackedAccessInfo : FRHITrackedAccess
	{
		FRHIViewableResource* Resource;
		FRHITrackedAccessInfo(FRHIViewableResource* InResource, ERHIAccess InAccess, ERHIPipeline InPipelines)
			: FRHITrackedAccess{InAccess, InPipelines}, Resource(InResource) {}
		auto GetResource() const -> FRHIViewableResource* { return Resource; }
	};

	struct FRHITransitionInfo : FRHIResourceRange
	{
		ERHIAccess ExpectedBefore;
		ERHIAccess RequiredAfter;
		bool bDiscardTextureContents = false;

		FRHITransitionInfo(FRHIBuffer* InBuffer, ERHIAccess Before, ERHIAccess After)
			: FRHIResourceRange(InBuffer), ExpectedBefore(Before), RequiredAfter(After) {}
		FRHITransitionInfo(FRHITexture* InTexture, FRHITextureSubresourceRange InRange,
			ERHIAccess Before, ERHIAccess After, bool Discard = false)
			: FRHIResourceRange(InTexture, InRange), ExpectedBefore(Before), RequiredAfter(After), bDiscardTextureContents(Discard) {}

		RHI_API FRHITransitionInfo(FRHITexture* Texture, ERHIAccess Before, ERHIAccess After);

		static auto Whole(FRHIBuffer* Buffer, ERHIAccess Before, ERHIAccess After) -> FRHITransitionInfo { return {Buffer, Before, After}; }
		static auto Whole(FRHITexture* Texture, ERHIAccess Before, ERHIAccess After) -> FRHITransitionInfo { return {Texture, Before, After}; }
		bool NeedsTrackedAccess() const
		{
			return ExpectedBefore == ERHIAccess::Tracked || RequiredAfter == ERHIAccess::Tracked;
		}
		auto operator==(const FRHITransitionInfo&) const -> bool = default;
	};

	inline bool NeedsTrackedAccess(std::span<const FRHITransitionInfo> Infos)
	{
		return std::ranges::any_of(Infos, &FRHITransitionInfo::NeedsTrackedAccess);
	}

	// Queue endpoints are fixed by scheduling. Each resource retains its own source mask.
	class FRHIResolvedTransitionBatch final
	{
	public:
		struct FEntry
		{
			FRHITransitionInfo Barrier;
			ERHIPipeline SrcPipelines;
		};

		FRHIResolvedTransitionBatch(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline)
			: FRHIResolvedTransitionBatch(Infos, Pipeline, Pipeline) {}
		RHI_API FRHIResolvedTransitionBatch(std::span<const FRHITransitionInfo> Infos,
			ERHIPipeline Source, ERHIPipeline Destination);
		auto Entries() const & -> std::span<const FEntry> { return Items.View(); }
		auto Entries() const && -> std::span<const FEntry> = delete;

		const ERHIPipeline SrcPipeline;
		const ERHIPipeline DstPipeline;

	private:
		TInlineArray<FEntry, 4> Items;
	};

	struct FRHIQueueCapabilities;
	class IRHIComputeContext;
	namespace RHIValidation { class FTracker; struct FTransitionFence; }

	// Resource descriptors name effective pipelines. An execution-only
	// descriptor retains the logical edge until creation resolves fallback.
	constexpr auto ResolveRHIPipeline(ERHIPipeline Requested, bool bAllowAsync) -> ERHIPipeline
	{
		if (!bAllowAsync && Requested == ERHIPipeline::AsyncCompute)
			return ERHIPipeline::Graphics;
		return Requested;
	}

	struct FRHITransitionDesc final
	{
		ERHIPipeline SrcPipeline = ERHIPipeline::None;
		ERHIPipeline DstPipeline = ERHIPipeline::None;
		std::vector<FRHITransitionInfo> Infos;
		// Execution-only edges can collapse by scheduling policy even on
		// devices with two physical queues. Resource endpoints are already effective.
		bool bAllowAsyncCompute = true;

		RHI_API bool IsSupported(const FRHIQueueCapabilities& Queues) const;
	};

	// Execution-local, single-use begin/end transition metadata. The object owns
	// every referenced resource until both recorded commands and backend use end.
	class FRHITransition
	{
	public:
		RHI_API virtual ~FRHITransition();
		auto GetSrcPipeline() const -> ERHIPipeline { return Description.SrcPipeline; }
		auto GetDstPipeline() const -> ERHIPipeline { return Description.DstPipeline; }
		bool IsCrossPipeline() const { return GetSrcPipeline() != GetDstPipeline(); }
		auto GetInfos() const -> const std::vector<FRHITransitionInfo>& { return Description.Infos; }

		auto GetResolvedBatch() const -> const FRHIResolvedTransitionBatch&
		{
			require(Resolved.has_value());
			return *Resolved;
		}

	protected:
		RHI_API FRHITransition(FRHITransitionDesc InDesc, const FRHIQueueCapabilities& Queues);

	private:
		friend class FDynamicRHI;
		friend class FRHICommandListBase;
#if ENABLE_RHI_VALIDATION
		friend class RHIValidation::FTracker;
		std::shared_ptr<RHIValidation::FTransitionFence> ValidationFence;
#endif
		enum class EReplay : uint8 { Begin, End, Unavailable };
		const FRHITransitionDesc Description;
		std::atomic<EReplay> Pending{EReplay::Begin};
		const size_t* ReplayOwner = nullptr;
		void ReplayTransition(IRHIComputeContext& Context, size_t& Open, const std::shared_ptr<FRHITransition>& Self, bool bBegin);
		std::optional<FRHIResolvedTransitionBatch> Resolved;
		std::vector<TRefCountPtr<FRHIResource>> Owners;
	};
}
