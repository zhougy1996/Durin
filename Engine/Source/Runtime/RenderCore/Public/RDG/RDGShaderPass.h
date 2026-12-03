#pragma once

#include "RDG/RDG.h"
#include "Shader/Shader.h"

namespace Durin
{
	// Supply every shader instance the callback may submit.
	template<CRDGParameters ParameterStruct, typename ExecuteFunction>
	auto AddComputePass(FRDGBuilder& Graph, std::string_view Name,
		TRDGParametersRef<ParameterStruct>&& Parameters, std::initializer_list<const FShader*> Shaders,
		ExecuteFunction&& ExecuteCallback, std::initializer_list<std::string_view> PreserveBindings = {})
		-> FRDGPassHandle
	{
		ClearUnusedGraphResources(Parameters, Shaders, PreserveBindings);
		return Graph.AddPass(Name, ERDGPassType::Compute, std::move(Parameters),
			std::forward<ExecuteFunction>(ExecuteCallback));
	}

	// Raster options let RDG open the native render pass. Pass std::nullopt
	// when the callback owns the native render pass and attachment transitions.
	template<CRDGParameters ParameterStruct, typename ExecuteFunction>
	auto AddFullscreenPass(FRDGBuilder& Graph, std::string_view Name,
		TRDGParametersRef<ParameterStruct>&& Parameters, std::initializer_list<const FShader*> Shaders,
		ExecuteFunction&& ExecuteCallback, std::initializer_list<std::string_view> PreserveBindings = {},
		const std::optional<FRDGRasterPassOptions>& RasterOptions = FRDGRasterPassOptions{})
		-> FRDGPassHandle
	{
		ClearUnusedGraphResources(Parameters, Shaders, PreserveBindings);
		if (RasterOptions)
			return Graph.AddRasterPass(Name, std::move(Parameters),
				std::forward<ExecuteFunction>(ExecuteCallback), *RasterOptions);
		return Graph.AddPass(Name, ERDGPassType::Graphics, std::move(Parameters),
			std::forward<ExecuteFunction>(ExecuteCallback));
	}
}
