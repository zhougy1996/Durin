#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin::Testing
{
	inline auto EvaluateTestUniforms(std::shared_ptr<const FUniformExpressionSet> Expressions, FMaterialRenderRepresentation& Out,
		std::initializer_list<std::pair<FMaterialFieldKey, FMaterialParameterValue>> Values) -> bool
	{
		const auto& Layout = Expressions->Layout;
		FMaterialInstanceParameterSet Parameters;
		for (const auto& [Key, Value] : Values)
		{
			const auto Field = std::ranges::find(Layout.Fields, Key, &FMaterialRenderField::ParameterId);
			if (Field == Layout.Fields.end()) return false;
			Parameters.SetParameter(static_cast<uint32>(Field - Layout.Fields.begin()), Value);
		}
		return FUniformExpressionSet::Evaluate(std::move(Expressions), Parameters, Out);
	}

	inline auto EvaluateTestUniforms(const FMaterialRenderLayout& Layout, FMaterialRenderRepresentation& Out,
		std::initializer_list<std::pair<FMaterialFieldKey, FMaterialParameterValue>> Values) -> bool
	{
		auto Expressions = std::make_shared<FUniformExpressionSet>();
		Expressions->Layout = Layout;
		return EvaluateTestUniforms(std::move(Expressions), Out, Values);
	}
}
