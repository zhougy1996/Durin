#pragma once

#include "CoreMinimal.h"

#include "PipelineStateCache.h"
#include "RDG/RDGShaderPass.h"
#include "RHICommandList.h"
#include "Shader/GlobalShader.h"
#include "Shader/Shader.h"

namespace Durin::RendererPrivate
{
	template<typename ShaderType, typename BindPipeline>
	void DispatchComputeShaderWithPipeline(FRHICommandListImmediate& Commands,
		const TShaderRef<ShaderType>& Shader, const typename ShaderType::FParameters& Parameters,
		const FRDGParameterResolver& Resolver, std::array<uint32, 3> GroupCount, BindPipeline&& Bind)
	{
		check(!Commands.IsInsideRenderPass());
		Commands.SwitchPipeline(ERHIPipeline::Compute);
		Bind(Commands);
		SetShaderParameters(Commands, Shader, Parameters, Resolver);
		Commands.Dispatch(GroupCount[0], GroupCount[1], GroupCount[2]);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
	}

	template<typename ShaderType>
	void DispatchComputeShader(FRHICommandListImmediate& Commands, const FComputePipelineStateInitializer& Pipeline,
		const TShaderRef<ShaderType>& Shader, const typename ShaderType::FParameters& Parameters,
		const FRDGParameterResolver& Resolver, std::array<uint32, 3> GroupCount, FName PipelineName = {})
	{
		DispatchComputeShaderWithPipeline(Commands, Shader, Parameters, Resolver, GroupCount,
			[&](FRHICommandListImmediate& Cmd) { SetComputePipelineState(Cmd, Pipeline, PipelineName); });
	}

	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto AddComputePass(FRDGBuilder& Graph, std::string_view Name,
		TRDGParametersRef<typename ShaderType::FParameters>&& Parameters,
		const TShaderMapRef<ShaderType>& Shader, const FComputePipelineStateRef& Pipeline,
		std::array<uint32, 3> GroupCount, std::initializer_list<std::string_view> PreserveBindings = {})
		-> FRDGPassHandle
	{
		requiref(Pipeline && Pipeline->GetState() == ERHIPipelineState::Ready,
			"AddComputePass requires a ready compute pipeline");
		return Durin::AddComputePass(Graph, Name, std::move(Parameters), {Shader.GetShader()},
			[Shader, Pipeline, GroupCount](FRHICommandListImmediate& Commands,
				const typename ShaderType::FParameters& P, const FRDGParameterResolver& Resolver) {
				DispatchComputeShaderWithPipeline(Commands, Shader, P, Resolver, GroupCount,
					[&](FRHICommandListImmediate& Cmd) { Cmd.SetComputePipelineState(Pipeline); });
			}, PreserveBindings);
	}
}
