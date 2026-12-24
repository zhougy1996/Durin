#pragma once

#include "CoreMinimal.h"

#include "RHIAccess.h"
#include "RHIAPI.h"
#include "RHIFwd.h"
#include "RHIDefinitions.h"

namespace Durin
{
	class FRHIViewableResource;
	namespace RHIValidation { enum class EAccessCheck : uint8 { Exact, Binding, Publication, Rename }; }
	// One physical resource and an exact byte or image range.
	struct FRHIResourceRange
	{
		FRHIBuffer* Buffer = nullptr;
		FRHITexture* Texture = nullptr;
		uint64 Offset = 0;
		uint64 Size = 0;
		FRHITextureSubresourceRange Range{};

		FRHIResourceRange(FRHIBuffer* InBuffer, uint64 InOffset, uint64 InSize)
			: Buffer(InBuffer), Offset(InOffset), Size(InSize) {}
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
		bool bDiscardContents;

		FRHITransitionInfo(FRHIBuffer* InBuffer, uint64 InOffset, uint64 InSize,
			ERHIAccess Before, ERHIAccess After, bool Discard = false)
			: FRHIResourceRange(InBuffer, InOffset, InSize), ExpectedBefore(Before), RequiredAfter(After), bDiscardContents(Discard) {}
		FRHITransitionInfo(FRHITexture* InTexture, FRHITextureSubresourceRange InRange,
			ERHIAccess Before, ERHIAccess After, bool Discard = false)
			: FRHIResourceRange(InTexture, InRange), ExpectedBefore(Before), RequiredAfter(After), bDiscardContents(Discard) {}

		RHI_API FRHITransitionInfo(FRHIBuffer* Buffer, ERHIAccess Before, ERHIAccess After);
		RHI_API FRHITransitionInfo(FRHITexture* Texture, ERHIAccess Before, ERHIAccess After);

		static auto Whole(FRHIBuffer* Buffer, ERHIAccess Before, ERHIAccess After) -> FRHITransitionInfo { return {Buffer, Before, After}; }
		static auto Whole(FRHITexture* Texture, ERHIAccess Before, ERHIAccess After) -> FRHITransitionInfo { return {Texture, Before, After}; }
		auto operator==(const FRHITransitionInfo&) const -> bool = default;
	};

	struct FRHIQueueCapabilities;
	class IRHIComputeContext;
	namespace RHIValidation { class FTracker; struct FTransitionFence; }

	// Resource descriptors name effective pipelines. An execution-only
	// descriptor retains the logical edge until creation resolves fallback.
	constexpr auto ResolveRHIPipelines(ERHIPipeline Requested, bool bAllowAsync) -> ERHIPipeline
	{
		if (!bAllowAsync && (Requested == ERHIPipeline::AsyncCompute || Requested == ERHIPipeline::All))
			return ERHIPipeline::Graphics;
		return Requested;
	}

	constexpr bool HasRHIPipeline(ERHIPipeline Mask, ERHIPipeline Pipeline)
	{
		return IsSingleRHIPipeline(Pipeline) && (uint8(Mask) & uint8(Pipeline)) != 0;
	}

	struct FRHITransitionDesc final
	{
		ERHIPipeline SrcPipelines = ERHIPipeline::None;
		ERHIPipeline DstPipelines = ERHIPipeline::None;
		std::vector<FRHITransitionInfo> Infos;
		// Execution-only edges can collapse by scheduling policy even on
		// devices with two physical queues. Resource masks are already effective.
		bool bAllowAsyncCompute = true;

		RHI_API bool IsSupported(const FRHIQueueCapabilities& Queues) const;
	};

	// Execution-local, single-use begin/end transition metadata. The object owns
	// every referenced resource until both recorded commands and backend use end.
	class FRHITransition
	{
	public:
		RHI_API virtual ~FRHITransition();
		auto GetSrcPipelines() const -> ERHIPipeline { return Description.SrcPipelines; }
		auto GetDstPipelines() const -> ERHIPipeline { return Description.DstPipelines; }
		// Unequal masks on two pipelines contain one non-local pair.
		auto GetSignalPipeline() const -> ERHIPipeline
		{
			static_assert(uint8(ERHIPipeline::Num) == 2);
			if (GetSrcPipelines() == GetDstPipelines()) return ERHIPipeline::None;
			return HasRHIPipeline(GetSrcPipelines(), ERHIPipeline::Graphics)
				&& HasRHIPipeline(GetDstPipelines(), ERHIPipeline::AsyncCompute)
				? ERHIPipeline::Graphics : ERHIPipeline::AsyncCompute;
		}
		auto GetWaitPipeline() const -> ERHIPipeline
		{
			const auto Signal = GetSignalPipeline();
			if (Signal == ERHIPipeline::None) return ERHIPipeline::None;
			return Signal == ERHIPipeline::Graphics ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
		}
		auto GetInfos() const -> std::span<const FRHITransitionInfo> { return Description.Infos; }

		auto GetResolvedInfos() const -> std::span<const FRHITransitionInfo> { return Resolved.empty() ? Description.Infos : Resolved; }

	protected:
		RHI_API FRHITransition(FRHITransitionDesc InDesc, const FRHIQueueCapabilities& Queues);

	private:
		friend class FDynamicRHI;
		friend class FRHICommandListBase;
#if ENABLE_RHI_VALIDATION
		friend class RHIValidation::FTracker;
		std::shared_ptr<RHIValidation::FTransitionFence> ValidationFence;
#endif
		struct FParticipants
		{
			ERHIPipeline Sources;
			ERHIPipeline Destinations;
		};
		const FRHITransitionDesc Description;
		std::atomic<FParticipants> Pending;
		const size_t* ReplayOwner = nullptr;
		void ExecuteParticipant(IRHIComputeContext& Context, size_t& Open, const std::shared_ptr<FRHITransition>& Self, bool bBegin);
		std::vector<FRHITransitionInfo> Resolved;
		std::vector<TRefCountPtr<FRHIResource>> Owners;
	};
}
