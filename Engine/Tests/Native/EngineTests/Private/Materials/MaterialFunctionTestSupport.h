#pragma once

#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialFunction.h"

namespace Durin::Testing
{
	template<class TOwner> auto GetFunctionCalls(const TOwner& Owner) -> std::vector<const DMaterialExpressionFunctionCall*>
	{
		std::vector<const DMaterialExpressionFunctionCall*> Calls;
		for (const auto& Expression : Owner.GetExpressionCollection().Expressions)
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) Calls.push_back(Call);
		return Calls;
	}

	inline auto FunctionPort(uint32 Id, EMaterialProgramValueType Type, std::string Name)
		-> FMaterialFunctionPort
	{
		return {.Id = {0xa04759c1, 1, 2, Id}, .Type = Type, .Name = std::move(Name)};
	}
}
