#pragma once

#include "DynamicRHI.h"

namespace Durin
{
	// White-box tests drive translation and validation without a command list executor.
	struct FRHISubmissionTestAccess
	{
		static auto Acquire(FDynamicRHI& RHI, ERHIPipeline Pipeline) { return RHI.RHIGetCommandContext(Pipeline); }
		static auto AcquireChild(FDynamicRHI& RHI, const FRHIParallelRenderPassState& Pass)
		{
			return RHI.RHIGetParallelCommandContext(Pass);
		}
		static auto Finalize(FDynamicRHI& RHI, FDynamicRHI::FRHIFinalizeContextsArgs&& Args)
		{
			return RHI.RHIFinalizeContexts(std::move(Args));
		}
		static auto Local(IRHICommandContext& Context) { return Context.RHIFinalizeLocalCommands(); }
		static auto& Submission(IRHICommandContext& Context) { return Context.RHIGetCommandSubmission(); }
		static void Submit(IRHICommandContext& Context, std::unique_ptr<IRHIPlatformCommandBatch> Batch)
		{
			Context.RHISubmitCommands(std::move(Batch));
		}
		static void SubmitFrame(IRHICommandContext& Context)
		{
			Context.RHISubmitCommands(Context.RHIFinalizeForEndFrame());
		}
		static void Discard(IRHICommandContext& Context) { Context.RHIFinalizePendingCommands().reset(); }
	};
}
