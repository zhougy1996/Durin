#pragma once

#include "CoreMinimal.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialPreshaderValidation.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin::Testing
{
	inline auto MakeUniformProgram(FUniformExpressionData Data = {}) -> FUniformProgramResult
	{
		Data.Layout.UniformPayloadSize = MaterialUniformHeaderBytes + static_cast<uint32>(Data.Preshader.OutputWidths.size()) * 16;
		Data.Layout.Identity = ComputeRenderLayoutIdentity(Data.Layout);
		return FUniformProgramAdmission::Admit(std::move(Data));
	}

	inline auto EvaluateTestUniforms(FUniformProgram Expressions, FMaterialRenderRepresentation& Out,
		std::initializer_list<std::pair<FMaterialFieldKey, FMaterialParameterValue>> Values) -> bool
	{
		FMaterialUniformInputs Parameters(Expressions);
		for (const auto& [Key, Value] : Values)
		{
			const auto Input = Expressions->FindInput(Key);
			if (!Input || !Parameters.SetParameter(*Input, Value)) return false;
		}
		return FUniformExpressionSet::Evaluate(std::move(Expressions), Parameters, Out);
	}
}
