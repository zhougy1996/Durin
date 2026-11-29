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
		const char* Hint;
	};

	inline constexpr FMaterialGraphCreationShortcut MaterialGraphCreationShortcuts[] = {
		{ImGuiKey_1, &DMaterialExpressionScalarConstant::StaticClass, "1 + LMB"},
		{ImGuiKey_2, &DMaterialExpressionVector2Constant::StaticClass, "2 + LMB"},
		{ImGuiKey_3, &DMaterialExpressionVector3Constant::StaticClass, "3 + LMB"},
		{ImGuiKey_4, &DMaterialExpressionVector4Constant::StaticClass, "4 + LMB"},
		{ImGuiKey_A, &DMaterialExpressionAdd::StaticClass, "A + LMB"},
		{ImGuiKey_M, &DMaterialExpressionMultiply::StaticClass, "M + LMB"},
		{ImGuiKey_L, &DMaterialExpressionLerp::StaticClass, "L + LMB"},
		{ImGuiKey_U, &DMaterialExpressionTextureCoordinates::StaticClass, "U + LMB"},
		{ImGuiKey_S, &DMaterialExpressionScalarParameter::StaticClass, "S + LMB"},
		{ImGuiKey_V, &DMaterialExpressionVector4Parameter::StaticClass, "V + LMB"},
		{ImGuiKey_T, &DMaterialExpressionTextureSampleParameter2D::StaticClass, "T + LMB"},
	};

	inline auto GetCreationShortcutHint(const FMaterialGraphCatalogEntry& Entry) -> const char*
	{
		for (const auto& Shortcut : MaterialGraphCreationShortcuts)
			if (Entry.ExpressionClass == Shortcut.GetExpressionClass())
				return Shortcut.Key >= ImGuiKey_1 && Shortcut.Key <= ImGuiKey_4 ? "1/2/3/4 + LMB" : Shortcut.Hint;
		return "";
	}
}
