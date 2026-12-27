#pragma once

#include "CoreMinimal.h"


#include "Materials/MaterialExpression.h"

#include "MaterialExpressionNumeric.gen.h"

namespace Durin
{
	// Groups numeric expressions; concrete families own their applicable pins and defaults.
	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialExpressionNumeric : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionNumeric(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override;

	protected:
		ENGINE_API auto GetNumericInputInfo(int32 Index, std::initializer_list<std::string_view> Names,
			MaterialPins::FTypes Types = MaterialPins::Numeric, bool bAllowImplicitCast = true) const
			-> FMaterialExpressionInputInfo;
#endif
	};

	// Numeric operators whose result takes its width from their operands.
	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialExpressionOperandArithmetic : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionOperandArithmetic(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override;
#endif
	};

}
