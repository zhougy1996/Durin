#pragma once

#if DURIN_WITH_EDITOR
#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"

namespace Durin
{
	// The visitor borrows stored connection fields for the duration of the call.
	template<typename Visitor>
	auto VisitMaterialExpressionInputs(DMaterialExpression& Expression, Visitor&& Visit) -> void
	{
		Expression.VisitStoredInputs([&](uint32 Index, FMaterialExpressionInput& Input) { Visit(Index, Input); });
	}

	// Visit stored connections without materializing absent attribute defaults.
	template<typename Visitor>
	auto VisitStoredMaterialInputs(DMaterialExpression& Expression, Visitor&& Visit) -> void
	{
		Expression.VisitStoredInputs([&](uint32, FMaterialExpressionInput& Input) { Visit(Input); });
	}
}
#endif
