#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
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

		WATER_API auto GetCreationName() const -> std::string_view override;
		WATER_API auto GetCreationDescription() const -> std::string_view override;
		WATER_API auto GetMenuCategory() const -> std::string_view override;
#if DURIN_WITH_EDITORONLY_DATA
		WATER_API auto GetOutputs() const -> std::span<const FMaterialExpressionOutput> override;
#endif
		auto GetShaderFunctionSource() const -> std::string_view override { return "/Plugins/Water/GerstnerWaves.slang"; }
#if DURIN_WITH_EDITOR
		WATER_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
