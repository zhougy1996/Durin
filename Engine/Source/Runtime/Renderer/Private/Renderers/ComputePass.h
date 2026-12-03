#pragma once

#include "CoreMinimal.h"

#include "PipelineStateCache.h"
#include "RHICommandList.h"
#include "Shader/Shader.h"

namespace Durin::RendererPrivate
{
	template<typename ShaderType>
	void DispatchComputeShader(FRHICommandListImmediate& Commands, const FComputePipelineStateInitializer& Pipeline,
		const TShaderRef<ShaderType>& Shader, const typename ShaderType::FParameters& Parameters,
		const FRDGParameterResolver& Resolver, std::array<uint32, 3> GroupCount, FName PipelineName = {})
	{
		check(!Commands.IsInsideRenderPass());
		Commands.SwitchPipeline(ERHIPipeline::Compute);
		SetComputePipelineState(Commands, Pipeline, PipelineName);
		SetShaderParameters(Commands, Shader, Parameters, Resolver);
		Commands.Dispatch(GroupCount[0], GroupCount[1], GroupCount[2]);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
	}
}
