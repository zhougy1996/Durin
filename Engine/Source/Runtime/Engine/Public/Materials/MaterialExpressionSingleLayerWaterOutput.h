#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialCustomOutput.h"

#include "MaterialExpressionSingleLayerWaterOutput.gen.h"

namespace Durin
{
	namespace SingleLayerWater
	{
		inline constexpr FGuid Scattering{0x4d415454,0x52505250,1,14};
		inline constexpr FGuid Absorption{0x4d415454,0x52505250,1,15};
		inline constexpr FGuid PhaseG{0x4d415454,0x52505250,1,16};
		inline constexpr FGuid ColorScale{0x4d415454,0x52505250,1,17};
	}

	// Material output terminal. Its inputs become independent pixel roots.
	DCLASS()
	class DMaterialExpressionSingleLayerWaterOutput : public DMaterialExpressionCustomOutput
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSingleLayerWaterOutput(const FObjectInitializer& Initializer)
			: Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput ScatteringCoefficients;
		DPROPERTY()
		FMaterialExpressionInput AbsorptionCoefficients;
		DPROPERTY()
		FMaterialExpressionInput PhaseG;
		DPROPERTY()
		FMaterialExpressionInput ColorScaleBehindWater;

		ENGINE_API static auto GetStaticOutputDefinition() -> const FMaterialCustomOutputDefinition&;

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto GetKeywords() const -> std::string_view override;
		auto GetOutputDefinition() const -> const FMaterialCustomOutputDefinition& override
		{
			return GetStaticOutputDefinition();
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
