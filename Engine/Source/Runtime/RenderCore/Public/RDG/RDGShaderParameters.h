#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGParameters.h"
#include "RenderCoreAPI.h"
#include "Shader/Shader.h"

namespace Durin
{
	RENDERCORE_API auto SetRDGShaderParametersImpl(
		FRHIComputeCommandList& RHICmdList,
		FRHIShader* RHIShader,
		std::string_view ShaderName,
		EShaderFrequency ShaderFrequency,
		const FShaderParameterBindings& ParameterBindings,
		const FRDGParametersMetadata* GraphMetadata,
		const FShaderParametersMetadata* OrdinaryParametersMetadata,
		const void* ParameterData,
		const void* DrawParameterData = nullptr
	) -> void;

	namespace RDGPrivate
	{
		RENDERCORE_API auto ClearUnusedGraphResourcesImpl(void* Parameters,
			const FRDGParameterLayout& Layout, std::span<const FShader* const> Shaders) -> void;
	}

	// Call before registration for fields used only as shader bindings. Supply every shader
	// the pass may submit. Unannotated fields are preserved.
	template<CRDGParameters ParameterStruct>
	auto ClearUnusedGraphResources(TRDGParametersRef<ParameterStruct>& Parameters,
		std::span<const FShader* const> Shaders) -> void
	{
		if (const auto* Layout = GetRDGParameterLayout<ParameterStruct>(); Layout)
			RDGPrivate::ClearUnusedGraphResourcesImpl(std::addressof(Parameters.Get()), *Layout, Shaders);
	}

	template<CRDGParameters ParameterStruct>
	auto ClearUnusedGraphResources(TRDGParametersRef<ParameterStruct>& Parameters,
		std::initializer_list<const FShader*> Shaders) -> void
	{
		ClearUnusedGraphResources(Parameters,
			std::span<const FShader* const>(Shaders.begin(), Shaders.size()));
	}

	template<CRDGParameters ParameterStruct, typename ShaderType>
	auto ClearUnusedGraphResources(TRDGParametersRef<ParameterStruct>& Parameters,
		const TShaderRef<ShaderType>& Shader) -> void
	{
		ClearUnusedGraphResources(Parameters, {Shader.GetShader()});
	}

	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto SetShaderParameters(FRHIComputeCommandList& Commands, const TShaderRef<ShaderType>& Shader,
		const typename ShaderType::FParameters& Parameters) -> void
	{
		const auto* Content = Shader.GetShader();
		require(Content && Content->GetType());
		const auto& Type = *Content->GetType();
		SetRDGShaderParametersImpl(Commands, Shader.GetRHIShader(), Type.GetName(), Type.GetFrequency(),
			Content->GetBindings(), ShaderType::FParameters::GetRDGParametersMetadata(), Type.GetParametersMetadata(), &Parameters);
	}

	// Graph bindings always come from the executing pass. A same-layout payload
	// can supply ordinary values that only become known at recording time.
	template<typename ShaderType, CRDGParameters PassType>
		requires (!CRDGParameters<typename ShaderType::FParameters> || std::same_as<PassType, typename ShaderType::FParameters>)
	auto SetShaderParameters(FRHIComputeCommandList& Commands, const TShaderRef<ShaderType>& Shader,
		const PassType& Pass, const typename ShaderType::FParameters& DrawParameters) -> void
	{
		const auto* Content = Shader.GetShader();
		require(Content && Content->GetType());
		const auto& Type = *Content->GetType();
		const auto* Metadata = Type.GetParametersMetadata();
		require(Metadata && Metadata->StructSize == sizeof(DrawParameters));
		SetRDGShaderParametersImpl(Commands, Shader.GetRHIShader(), Type.GetName(), Type.GetFrequency(),
			Content->GetBindings(), PassType::GetRDGParametersMetadata(), Metadata, &Pass, &DrawParameters);
	}
}
