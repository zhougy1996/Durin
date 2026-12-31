#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGParameters.h"
#include "RenderCoreAPI.h"
#include "Shader/Shader.h"

namespace Durin
{
	namespace RDGPrivate
	{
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
			Content->GetBindings().GetEntries());
	}
}
