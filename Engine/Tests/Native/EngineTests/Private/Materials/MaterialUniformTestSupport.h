#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin::Testing
{
	inline auto CompileDirectUniforms(std::span<const FMaterialCompilerParameterDeclaration> Parameters,
		const FMaterialCompilerResourceLimits& Limits = {}) -> std::expected<FUniformExpressionSet, FMaterialLayoutValidationResult>
	{
		auto Uniforms = FUniformExpressionSet::DeclareInputs(Parameters);
		if (!Uniforms) return Uniforms;
		const auto Count = static_cast<uint16>(Uniforms->NumericParameters.size());
		for (uint16 I = 0; I < Count; ++I)
		{
			const auto Width = static_cast<uint8>(MaterialNumericSize(Uniforms->NumericParameters[I].Type) / sizeof(float));
			if (!Width) return std::unexpected(FMaterialLayoutValidationResult{EMaterialLayoutError::InvalidType});
			Uniforms->Preshader.Loads.push_back({I, Uniforms->Preshader.AllocateOutput(Width), 0, Width});
		}
		if (const auto Valid = Uniforms->Finalize(Limits); !Valid)
			return std::unexpected(Valid);
		return Uniforms;
	}

	inline auto EvaluateTestUniforms(std::shared_ptr<const FUniformExpressionSet> Expressions, FMaterialRenderRepresentation& Out,
		std::initializer_list<std::pair<FMaterialFieldKey, FMaterialParameterValue>> Values) -> bool
	{
		FMaterialInstanceParameterSet Parameters;
		for (const auto& [Key, Value] : Values)
		{
			const auto Input = Expressions->FindInput(Key);
			if (!Input) return false;
			Parameters.SetParameter(*Input, Value);
		}
		return FUniformExpressionSet::Evaluate(std::move(Expressions), Parameters, Out);
	}
}
