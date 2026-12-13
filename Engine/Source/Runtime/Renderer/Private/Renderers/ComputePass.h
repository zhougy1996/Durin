#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGShaderParameters.h"

#include "PipelineStateCache.h"
#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "Shader/GlobalShader.h"
#include "Shader/Shader.h"

namespace Durin::RendererPrivate
{
	template<typename ShaderType, typename BindPipeline>
	void DispatchComputeShaderWithPipeline(FRHICommandListImmediate& Commands,
		const TShaderRef<ShaderType>& Shader, const typename ShaderType::FParameters& Parameters,
		std::array<uint32, 3> GroupCount, BindPipeline&& Bind)
	{
		check(!Commands.IsInsideRenderPass());
		Commands.SwitchPipeline(ERHIPipeline::Compute);
		Bind(Commands);
		SetShaderParameters(Commands, Shader, Parameters);
		Commands.Dispatch(GroupCount[0], GroupCount[1], GroupCount[2]);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
	}

	template<typename ShaderType>
	void DispatchComputeShader(FRHICommandListImmediate& Commands, const FComputePipelineStateInitializer& Pipeline,
		const TShaderRef<ShaderType>& Shader, const typename ShaderType::FParameters& Parameters,
		std::array<uint32, 3> GroupCount, FName PipelineName = {})
	{
		DispatchComputeShaderWithPipeline(Commands, Shader, Parameters, GroupCount,
			[&](FRHICommandListImmediate& Cmd) { SetComputePipelineState(Cmd, Pipeline, PipelineName); });
	}

	template<typename ShaderType>
	auto MakeComputePipelineInitializer(const TShaderMapRef<ShaderType>& Shader, bool bRequired = true)
		-> FComputePipelineStateInitializer
	{
		FComputePipelineStateInitializer Init;
		Init.ComputeShader = Shader.GetRHIShader(bRequired);
		if (Init.ComputeShader) Init.PipelineLayout = Shader.GetPipelineLayout();
		return Init;
	}

	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto AddComputePass(FRDGBuilder& Graph, std::string_view Name,
		TRDGParametersRef<typename ShaderType::FParameters>& Parameters,
		const TShaderMapRef<ShaderType>& Shader, std::array<uint32, 3> GroupCount)
		-> FRDGPassHandle
	{
		ClearUnusedGraphResources(Parameters, Shader);
		return Graph.AddPass(Name, ERDGPassType::Compute, Parameters,
			[Shader, GroupCount, PipelineName = FName(Name)](FRHICommandListImmediate& Commands,
				const typename ShaderType::FParameters& P) {
				DispatchComputeShader(Commands, MakeComputePipelineInitializer(Shader), Shader, P, GroupCount, PipelineName);
			});
	}

	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto AddComputePass(FRDGBuilder& Graph, std::string_view Name,
		TRDGParametersRef<typename ShaderType::FParameters>& Parameters,
		const TShaderMapRef<ShaderType>& Shader, const FComputePipelineStateRef& Pipeline,
		std::array<uint32, 3> GroupCount)
		-> FRDGPassHandle
	{
		requiref(Pipeline && Pipeline->GetState() == ERHIPipelineState::Ready,
			"AddComputePass requires a ready compute pipeline");
		ClearUnusedGraphResources(Parameters, Shader);
		return Graph.AddPass(Name, ERDGPassType::Compute, Parameters,
			[Shader, Pipeline, GroupCount](FRHICommandListImmediate& Commands,
				const typename ShaderType::FParameters& P) {
				DispatchComputeShaderWithPipeline(Commands, Shader, P, GroupCount,
					[&](FRHICommandListImmediate& Cmd) { Cmd.SetComputePipelineState(Pipeline); });
			});
	}
}
