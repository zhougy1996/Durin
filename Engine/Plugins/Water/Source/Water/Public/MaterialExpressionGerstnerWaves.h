#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "WaterAPI.h"
#include "MaterialExpressionGerstnerWaves.gen.h"

namespace Durin
{
	DCLASS(DisplayName = "Evaluate Gerstner Waves")
	class DMaterialExpressionGerstnerWaves : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionGerstnerWaves(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput DetailTexture;

		WATER_API auto GetCreationName() const -> std::string_view override;
		WATER_API auto GetCreationDescription() const -> std::string_view override;
		WATER_API auto GetMenuCategory() const -> std::string_view override;
		WATER_API auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override;
#if DURIN_WITH_EDITORONLY_DATA
		auto IsInputConnectionRequired(int32) const -> bool override { return false; }
		WATER_API auto GetOutputs() const -> std::span<const FMaterialExpressionOutput> override;
#endif
		WATER_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};
}
