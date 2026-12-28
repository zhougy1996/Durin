#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"

#include "MaterialEditorAPI.h"

namespace Durin::MaterialEditor
{
	// Process-lifetime class adapter. All class pointers are borrowed from reflection.
	// Reflected descriptions copy immutable creation information from class defaults.
	struct FMaterialExpressionDescription
	{
		DClass* ExpressionClass;
		std::string_view Category;
		std::string_view Name;
		std::string_view Description;
		std::string_view SearchKeywords;
		std::optional<FMaterialExpressionTextureSample> TextureSample;
		bool bRequiresAsset = false;
		bool bShowInPalette = true;
		bool bRegisterForEditorCreation = true;
	};

	MATERIALEDITOR_API auto GetMaterialExpressionInputFallback(const DMaterialExpression& Expression, int32 Index)
		-> std::vector<float>;
	MATERIALEDITOR_API auto GetMaterialExpressionDescriptions() -> const std::vector<FMaterialExpressionDescription>&;
	MATERIALEDITOR_API auto FindMaterialExpressionDescription(const DClass* Class) -> const FMaterialExpressionDescription*;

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
