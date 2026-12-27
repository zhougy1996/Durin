#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "WaterAPI.h"
#include "MaterialExpressionWaterDetail.gen.h"

namespace Durin
{
	DCLASS(DisplayName = "Water Four-Way Ripples")
	class DMaterialExpressionWaterFourWay : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionWaterFourWay(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput Texture;
		DPROPERTY()
		FMaterialExpressionInput RepeatMeters;
		DPROPERTY()
		FMaterialExpressionInput Speed;
		DPROPERTY()
		FMaterialExpressionInput Strength;

		auto GetCreationName() const -> std::string_view override { return "Water Four-Way Ripples"; }
		auto GetCreationDescription() const -> std::string_view override { return "Samples a world-space normal map along four diagonals and returns a signed XY slope."; }
		auto GetMenuCategory() const -> std::string_view override { return "Water"; }
		WATER_API auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override;
#if DURIN_WITH_EDITORONLY_DATA
		auto IsInputConnectionRequired(int32 Index) const -> bool override { return Index == 0; }
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float3);
		}
#endif
#if DURIN_WITH_EDITOR
		WATER_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS(DisplayName = "Water River Flow")
	class DMaterialExpressionWaterRiverFlow : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionWaterRiverFlow(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput Texture;
		DPROPERTY()
		FMaterialExpressionInput RepeatMeters;
		DPROPERTY()
		FMaterialExpressionInput CycleSeconds;
		DPROPERTY()
		FMaterialExpressionInput Strength;
		DPROPERTY()
		FMaterialExpressionInput SpeedMultiplier;
		DPROPERTY()
		FMaterialExpressionInput FullStrengthSpeed;
		DPROPERTY()
		FMaterialExpressionInput NoiseScale;
		DPROPERTY()
		FMaterialExpressionInput NoiseAmount;

		auto GetCreationName() const -> std::string_view override { return "Water River Flow"; }
		auto GetCreationDescription() const -> std::string_view override { return "Advects a normal texture along Water Zone river velocity with two overlapping phases."; }
		auto GetMenuCategory() const -> std::string_view override { return "Water"; }
		WATER_API auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override;
#if DURIN_WITH_EDITORONLY_DATA
		auto IsInputConnectionRequired(int32 Index) const -> bool override { return Index == 0; }
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float3);
		}
#endif
#if DURIN_WITH_EDITOR
		WATER_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS(DisplayName = "Water Detail Blend")
	class DMaterialExpressionWaterDetailBlend : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionWaterDetailBlend(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput NearSlope;
		DPROPERTY()
		FMaterialExpressionInput FarSlope;
		DPROPERTY()
		FMaterialExpressionInput StartMeters;
		DPROPERTY()
		FMaterialExpressionInput LengthMeters;
		DPROPERTY()
		FMaterialExpressionInput FresnelPower;
		DPROPERTY()
		FMaterialExpressionInput GrazingStrength;

		auto GetCreationName() const -> std::string_view override { return "Water Detail Blend"; }
		auto GetCreationDescription() const -> std::string_view override { return "Blends near and far slopes, masks rivers and returns a tangent-space detail normal."; }
		auto GetMenuCategory() const -> std::string_view override { return "Water"; }
		WATER_API auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override;
#if DURIN_WITH_EDITORONLY_DATA
		auto IsInputConnectionRequired(int32) const -> bool override { return false; }
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float3);
		}
#endif
#if DURIN_WITH_EDITOR
		WATER_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
