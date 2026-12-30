#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpression.h"
#include "Materials/MaterialParameters.h"

#include "MaterialExpressionParameter.gen.h"

namespace Durin
{
	// Nodes sharing a parameter ID must retain identical parameter definitions.
	DSTRUCT()
	struct FMaterialExpressionParameterMetadata
	{
		GENERATED_BODY()

		DPROPERTY()
		FGuid Id;

		DPROPERTY()
		FName Name;

		DPROPERTY()
		std::string DisplayName;

		DPROPERTY()
		FName GroupName;

		DPROPERTY()
		int32 SortOrder = 0;

		DPROPERTY()
		EMaterialParameterPresentation Presentation = EMaterialParameterPresentation::Default;

		auto operator==(const FMaterialExpressionParameterMetadata&) const -> bool = default;
	};

	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialExpressionParameter : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionParameter(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionParameterMetadata Metadata;

#if DURIN_WITH_EDITOR
		auto GetParameterValue() const -> std::optional<FMaterialParameterMetadata> override = 0;
		// Applies compatible shared fields without changing node identity or local sampling inputs.
		ENGINE_API auto SetParameterDefinition(const FMaterialParameterMetadata& Definition) -> std::expected<void, std::string>;

	protected:
		ENGINE_API auto MakeDefinition(FMaterialParameterValue Value) const
			-> FMaterialParameterMetadata;
#endif
	};
}
