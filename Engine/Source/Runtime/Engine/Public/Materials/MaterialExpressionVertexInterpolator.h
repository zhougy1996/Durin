#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionNumeric.h"

#include "MaterialExpressionVertexInterpolator.gen.h"

namespace Durin
{
	DCLASS()
	class DMaterialExpressionVertexInterpolator : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionVertexInterpolator(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;

		DPROPERTY()
		FMaterialNumericInput Input;
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
