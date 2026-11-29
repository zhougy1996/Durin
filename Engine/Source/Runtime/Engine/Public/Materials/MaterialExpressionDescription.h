#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialExpressionPins.h"

namespace Durin
{
	class DClass;
	class DMaterialExpression;

	// Process-lifetime class adapter; all class pointers are borrowed from reflection.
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

	ENGINE_API auto GetMaterialExpressionInputFallback(const DMaterialExpression& Expression, int32 Index)
		-> std::vector<float>;
	ENGINE_API auto GetMaterialExpressionDescriptions() -> std::span<const FMaterialExpressionDescription>;
	ENGINE_API auto FindMaterialExpressionDescription(const DClass* Class) -> const FMaterialExpressionDescription*;
}
