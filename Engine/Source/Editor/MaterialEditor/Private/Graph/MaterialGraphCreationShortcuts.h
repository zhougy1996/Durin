#pragma once

#include "CoreMinimal.h"

#include "MaterialGraphOperations.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "MonaImGui.h"

namespace Durin::MaterialEditor
{
	struct FMaterialGraphCreationShortcut
	{
		ImGuiKey Key;
		DClass* (*GetExpressionClass)();
		EMaterialProgramValueType Type;
		const char* Hint;
	};

	inline constexpr FMaterialGraphCreationShortcut MaterialGraphCreationShortcuts[] = {
		{ImGuiKey_1, &DMaterialExpressionScalarConstant::StaticClass, EMaterialProgramValueType::Float, "1 + LMB"},
		{ImGuiKey_2, &DMaterialExpressionVector2Constant::StaticClass, EMaterialProgramValueType::Float2, "2 + LMB"},
		{ImGuiKey_3, &DMaterialExpressionVector3Constant::StaticClass, EMaterialProgramValueType::Float3, "3 + LMB"},
		{ImGuiKey_4, &DMaterialExpressionVector4Constant::StaticClass, EMaterialProgramValueType::Float4, "4 + LMB"},
		{ImGuiKey_A, &DMaterialExpressionAdd::StaticClass, EMaterialProgramValueType::Float, "A + LMB"},
		{ImGuiKey_M, &DMaterialExpressionMultiply::StaticClass, EMaterialProgramValueType::Float, "M + LMB"},
		{ImGuiKey_L, &DMaterialExpressionLerp::StaticClass, EMaterialProgramValueType::Float, "L + LMB"},
		{ImGuiKey_U, &DMaterialExpressionTextureCoordinates::StaticClass, EMaterialProgramValueType::Float2, "U + LMB"},
		{ImGuiKey_S, &DMaterialExpressionScalarParameter::StaticClass, EMaterialProgramValueType::Float, "S + LMB"},
		{ImGuiKey_V, &DMaterialExpressionVector4Parameter::StaticClass, EMaterialProgramValueType::Float4, "V + LMB"},
		{ImGuiKey_T, &DMaterialExpressionTextureSampleParameter2D::StaticClass, EMaterialProgramValueType::Float4, "T + LMB"},
	};

	inline auto GetCreationShortcutHint(const FMaterialGraphCatalogEntry& Entry) -> const char*
	{
		for (const auto& Shortcut : MaterialGraphCreationShortcuts)
			if (Entry.ExpressionClass == Shortcut.GetExpressionClass() && (Entry.IsAdaptiveNumeric() || Entry.ResultType == Shortcut.Type))
				return Shortcut.Key >= ImGuiKey_1 && Shortcut.Key <= ImGuiKey_4 ? "1/2/3/4 + LMB" : Shortcut.Hint;
		return "";
	}
}
