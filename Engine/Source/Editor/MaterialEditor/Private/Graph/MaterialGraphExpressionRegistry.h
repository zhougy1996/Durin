#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"

#include "MaterialEditorAPI.h"
#include "Materials/MaterialExpressionDescription.h"

namespace Durin::MaterialEditor
{
	inline auto CanCreateMaterialExpressionDirectly(const FMaterialExpressionDescription& Description) -> bool
	{
		return Description.bRegisterForEditorCreation && !Description.bRequiresAsset;
	}

	inline auto AcceptsCreationSource(const DMaterialExpression& Default, EMaterialProgramValueType Source) -> bool
	{
		return Default.GetAuthoredInputCount() && Default.GetInputInfo(0).AcceptsType(Source);
	}

	MATERIALEDITOR_API auto NewRegisteredMaterialExpression(DClass* Class) -> DMaterialExpression*;

	template<typename Expression>
	auto NewRegisteredMaterialExpression() -> Expression*
	{
		return Cast<Expression>(NewRegisteredMaterialExpression(Expression::StaticClass()));
	}
}
