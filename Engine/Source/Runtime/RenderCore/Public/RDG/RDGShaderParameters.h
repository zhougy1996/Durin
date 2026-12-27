#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGParameters.h"
#include "RenderCoreAPI.h"
#include "Shader/Shader.h"

namespace Durin
{
	namespace RDGPrivate
	{
		RENDERCORE_API auto SetShaderParametersImpl(FRHIComputeCommandList& Commands, FShader& Shader,
			const FRDGParametersMetadata* Metadata, const void* Pass, const void* Draw) -> void;
		RENDERCORE_API auto ClearUnusedGraphResourcesImpl(void* Parameters,
			const FRDGParameterLayout& Layout, std::span<const FShaderParameterBinding> Bindings) -> void;
	}

	// Before registration, prune views used exclusively by this shader permutation.
	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto ClearUnusedGraphResources(const TShaderRef<ShaderType>& Shader, typename ShaderType::FParameters* Parameters) -> void
	{
		const auto* Content = Shader.GetShader();
		require(Content && Parameters);
		RDGPrivate::ClearUnusedGraphResourcesImpl(Parameters, *GetRDGParameterLayout<typename ShaderType::FParameters>(),
			Content->GetBindings().GetResources());
	}

	// Views belong to the registered pass. Ordinary values may be supplied at draw time.
	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto SetShaderParameters(FRHIComputeCommandList& Commands, const TShaderRef<ShaderType>& Shader,
		const typename ShaderType::FParameters& Pass, const typename ShaderType::FParameters& Draw) -> void
	{
		require(Shader.GetShader());
		RDGPrivate::SetShaderParametersImpl(Commands, *Shader.GetShader(),
			ShaderType::FParameters::GetRDGParametersMetadata(), &Pass, &Draw);
	}

	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto SetShaderParameters(FRHIComputeCommandList& Commands, const TShaderRef<ShaderType>& Shader,
		const typename ShaderType::FParameters& Parameters) -> void
	{
		SetShaderParameters(Commands, Shader, Parameters, Parameters);
	}
}
