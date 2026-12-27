#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialTypes.h"

#include "MaterialExpressionVector4Parameter.gen.h"

namespace Durin
{
	// Owns a concrete vector4 parameter value.
	DCLASS()
	class DMaterialExpressionVector4Parameter : public DMaterialExpressionParameter
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionVector4Parameter(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;

		DPROPERTY()
		FVector4 DefaultValue{0.0};

#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto GetParameterDefinition() const -> FMaterialParameterDefinition override;
		ENGINE_API auto GetOutputs() const -> std::span<const FMaterialExpressionOutput> override;
		ENGINE_API auto SetParameterValue(const FName& Name, const FMaterialParameterMetadata& Meta,
			EMaterialExpressionSetParameterValueFlags Flags = EMaterialExpressionSetParameterValueFlags::None) -> bool override;
#endif

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};
}
