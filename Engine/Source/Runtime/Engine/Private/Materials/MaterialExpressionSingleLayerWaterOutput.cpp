#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "Materials/MaterialCustomOutput.h"
#include "Shader/MaterialShader.h"
#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpressionBuild.h"
#endif
#include "MaterialCustomOutputRegistration.h"

namespace Durin
{
#if DURIN_WITH_EDITOR
	auto DMaterialExpressionSingleLayerWaterOutput::GetCreationName() const -> std::string_view { return GetDisplayName(); }
	auto DMaterialExpressionSingleLayerWaterOutput::GetCreationDescription() const -> std::string_view { return "Sets Single Layer Water inputs. Scattering and absorption coefficients are per meter."; }
	auto DMaterialExpressionSingleLayerWaterOutput::GetMenuCategory() const -> std::string_view { return "Surface"; }
	auto DMaterialExpressionSingleLayerWaterOutput::GetKeywords() const -> std::string_view { return "water refraction volume"; }
#endif
	auto DMaterialExpressionSingleLayerWaterOutput::GetStaticOutputDefinition() -> const FMaterialCustomOutputDefinition&
	{
		using T = EMaterialProgramValueType;
		constexpr auto Pixel = EMaterialEvaluationStage::Pixel;
		static constexpr std::array Slots{
			FMaterialCustomOutputSlot{SingleLayerWater::Scattering, "Scattering Coefficients (1/m)", {T::Float3, Pixel}, {}},
			FMaterialCustomOutputSlot{SingleLayerWater::Absorption, "Absorption Coefficients (1/m)", {T::Float3, Pixel}, {}},
			FMaterialCustomOutputSlot{SingleLayerWater::PhaseG, "Phase G", {T::Float, Pixel}, {}},
			FMaterialCustomOutputSlot{SingleLayerWater::ColorScale, "Color Scale Behind Water", {T::Float3, Pixel}, {1,1,1}}
		};
		static constexpr FMaterialCustomOutputDefinition Definition{"GetSingleLayerWaterMaterialOutput",
			"Single Layer Water Material", EMaterialShadingModel::SingleLayerWater, EMaterialShaderEntry::SingleLayerWater, Slots};
		return Definition;
	}
#if DURIN_WITH_EDITOR
	auto DMaterialExpressionSingleLayerWaterOutput::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (!ScatteringCoefficients.IsConnected() && !AbsorptionCoefficients.IsConnected() && !PhaseG.IsConnected())
			return Emitter.Fail("No inputs to Single Layer Water Material.");
		Emitter.SetCustomOutputs(GetOutputDefinition(),
			std::array{ScatteringCoefficients, AbsorptionCoefficients, PhaseG, ColorScaleBehindWater});
	}
#endif
	namespace
	{
		const FMaterialCustomOutputRegistration WaterOutputRegistration{DMaterialExpressionSingleLayerWaterOutput::GetStaticOutputDefinition()};
	}
}
