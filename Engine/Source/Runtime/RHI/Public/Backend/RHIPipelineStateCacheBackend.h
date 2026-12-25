#pragma once

#include "CoreMinimal.h"

#include "PipelineStateCache.h"
#include "Backend/RHIPipelineCompilation.h"
#include "Tasks/Task.h"

// Backend implementation seam. Do not include from renderer or feature code.
namespace Durin
{
	class FRHIPipelineStateCacheBackend final
	{
	public:
		static auto GetGraphicsPipeline(const FPipelineCompilation& Compilation) -> FGraphicsPipelineStateRHIRef { return Compilation.GetGraphicsPipeline(); }
		static auto GetComputePipeline(const FPipelineCompilation& Compilation) -> FComputePipelineStateRHIRef { return Compilation.GetComputePipeline(); }
		static auto GetGraphicsPipeline(const FPipelineState& Pipeline) -> FGraphicsPipelineStateRHIRef { return Pipeline.Compilation->GetGraphicsPipeline(); }
		static auto GetComputePipeline(const FPipelineState& Pipeline) -> FComputePipelineStateRHIRef { return Pipeline.Compilation->GetComputePipeline(); }
		RHI_API static auto GetDispatchPrerequisite(const FPipelineState& Pipeline) -> Tasks::FTask;
	};
}
