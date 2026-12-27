#pragma once

#include "CoreMinimal.h"

#include "Input/InputCoreTypes.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"

namespace Durin::MaterialEditor
{
	struct FMaterialGraphCreationShortcut
	{
		EKey Key;
		DClass* (*GetExpressionClass)();
	};

	inline constexpr FMaterialGraphCreationShortcut MaterialGraphCreationShortcuts[] = {
		{EKey::Num1, &DMaterialExpressionScalarConstant::StaticClass},
		{EKey::Num2, &DMaterialExpressionVector2Constant::StaticClass},
		{EKey::Num3, &DMaterialExpressionVector3Constant::StaticClass},
		{EKey::Num4, &DMaterialExpressionVector4Constant::StaticClass},
		{EKey::A, &DMaterialExpressionAdd::StaticClass},
		{EKey::M, &DMaterialExpressionMultiply::StaticClass},
		{EKey::L, &DMaterialExpressionLerp::StaticClass},
		{EKey::U, &DMaterialExpressionTextureCoordinates::StaticClass},
		{EKey::S, &DMaterialExpressionScalarParameter::StaticClass},
		{EKey::V, &DMaterialExpressionVector4Parameter::StaticClass},
		{EKey::T, &DMaterialExpressionTextureSampleParameter2D::StaticClass},
	};
}
