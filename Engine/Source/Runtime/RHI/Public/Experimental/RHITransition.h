#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "RHIDefinitions.h"
#include "../RHITransition.h"

namespace Durin
{
	struct FRHIQueueCapabilities;
	class IRHIComputeContext;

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
		auto GetInfos() const -> std::span<const FRHITransitionInfo> { return Description.Infos; }

		auto GetResolvedInfos() const -> std::span<const FRHITransitionInfo> { return Resolved.empty() ? Description.Infos : Resolved; }

	protected:
		RHI_API explicit FRHITransition(FRHITransitionDesc InDesc);

	private:
		friend class FDynamicRHI;
		friend class FRHICommandListBase;
		enum class EState : uint8 { Ready, Beginning, Begun, Ended };
		std::atomic<EState> State{EState::Ready};
		const size_t* ReplayOwner = nullptr;
		void ExecuteBegin(IRHIComputeContext& Context, size_t& Open, const std::shared_ptr<FRHITransition>& Self);
		void ExecuteEnd(IRHIComputeContext& Context, size_t& Open, const std::shared_ptr<FRHITransition>& Self);
		const FRHITransitionDesc Description;
		std::vector<FRHITransitionInfo> Resolved;
		std::vector<TRefCountPtr<FRHIResource>> Owners;
	};
}
