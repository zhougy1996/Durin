#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"

#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialParameters.h"

#include "MaterialExpressionTextureParameter.gen.h"

namespace Durin
{
	// A resource parameter owns texture sampling policy and its applicable usage hint.
	DCLASS()
	class DMaterialExpressionTextureParameter : public DMaterialExpressionParameter
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionTextureParameter(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialTextureValue DefaultValue;

		DPROPERTY()
		ETextureUsage TextureUsage = ETextureUsage::Color;

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto GetParameterValue() const -> std::optional<FMaterialParameterMetadata> override;
		ENGINE_API auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override;
		ENGINE_API auto SetParameterValue(const FName& Name, const FMaterialParameterMetadata& Meta,
			EMaterialExpressionSetParameterValueFlags Flags = EMaterialExpressionSetParameterValueFlags::None) -> bool override;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
