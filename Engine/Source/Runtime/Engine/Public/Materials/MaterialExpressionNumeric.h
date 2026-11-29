#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialIR.h"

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

		ENGINE_API auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override;
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override;
#endif

	protected:
		ENGINE_API auto GetNumericInputInfo(int32 Index, std::initializer_list<std::string_view> Names) const
			-> FMaterialExpressionInputInfo;
		ENGINE_API virtual auto GetNumericResultType(const MIR::FInstruction& Opcode) const -> std::optional<EMaterialProgramValueType>;
	};
}
