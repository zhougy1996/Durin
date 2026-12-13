#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "Materials/MaterialCustomOutput.h"
#include "Shader/MaterialShader.h"
#include "Materials/MaterialExpressionBuild.h"
#include "MaterialCustomOutputRegistration.h"

namespace Durin
{
	auto DMaterialExpressionSingleLayerWaterOutput::GetCreationName() const -> std::string_view { return GetDisplayName(); }
	auto DMaterialExpressionSingleLayerWaterOutput::GetCreationDescription() const -> std::string_view { return "Sets Single Layer Water inputs. Scattering and absorption coefficients are per meter."; }
	auto DMaterialExpressionSingleLayerWaterOutput::GetMenuCategory() const -> std::string_view { return "Surface"; }
	auto DMaterialExpressionSingleLayerWaterOutput::GetKeywords() const -> std::string_view { return "water refraction volume"; }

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
	auto DMaterialExpressionSingleLayerWaterOutput::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (Emitter.IsCompilingMaterial() && !ScatteringCoefficients.IsConnected() && !AbsorptionCoefficients.IsConnected() && !PhaseG.IsConnected())
			return Emitter.Fail("No inputs to Single Layer Water Material.");
		const std::array Pins{&ScatteringCoefficients, &AbsorptionCoefficients, &PhaseG, &ColorScaleBehindWater};
		std::array<std::optional<MIR::FValue>, 4> Args;
		for (size_t Index = 0; Index < Pins.size(); ++Index)
		{
			const auto& Pin = *Pins[Index];
			if (Pin.IsConnected()) Args[Index] = Emitter.Resolve(Pin);
			else if (Pin.OutputIndex != 0) return Emitter.Fail("Disconnected water input has an output selector.");
		}
		Emitter.SetCustomOutputs(GetOutputDefinition(), Args);
	}
	namespace
	{
		const FMaterialCustomOutputRegistration WaterOutputRegistration{DMaterialExpressionSingleLayerWaterOutput::GetStaticOutputDefinition()};
	}
}
