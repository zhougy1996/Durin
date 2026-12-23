#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "RHIDefinitions.h"
#include "../RHITransition.h"

namespace Durin
{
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
		friend class IRHICommandContext;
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
