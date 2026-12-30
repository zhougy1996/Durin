#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionNumeric.h"

#include "MaterialExpressionSwitch.gen.h"

namespace Durin
{
	DCLASS()
	class DMaterialExpressionStaticBoolConstant : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionStaticBoolConstant(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY(Edit)
		bool Value = false;

#if DURIN_WITH_EDITOR
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::StaticBool);
		}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	// Preserve the serialized class and field names of existing named switches.
	DCLASS()
	class DMaterialExpressionStaticBool : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionStaticBool(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY(Edit)
		FGuid DeclarationId;
		DPROPERTY(Edit)
		FName Name = "StaticBool";
		DPROPERTY(Edit)
		bool DefaultValue = false;

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetParameterValue() const -> std::optional<FMaterialParameterMetadata> override;
		ENGINE_API auto SetParameterValue(const FName& ParameterName, const FMaterialParameterMetadata& Meta,
			EMaterialExpressionSetParameterValueFlags Flags = EMaterialExpressionSetParameterValueFlags::None) -> bool override;

		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::StaticBool);
		}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS()
	class DMaterialExpressionStaticSwitch : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionStaticSwitch(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput Condition;
		DPROPERTY()
		FMaterialNumericInput FalseValue;
		DPROPERTY()
		FMaterialNumericInput TrueValue;

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Condition", "False", "True"}, Index == 0 ? MaterialPins::StaticBool : MaterialPins::Numeric, true);
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS()
	class DMaterialExpressionQualitySwitch : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionQualitySwitch(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialNumericInput DefaultValue;
		DPROPERTY()
		FMaterialExpressionInput Low;
		DPROPERTY()
		FMaterialExpressionInput High;

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Default", "Low", "High"});
		}

		auto IsInputConnectionRequired(int32 Index) const -> bool override
		{
			return Index == 0 && Super::IsInputConnectionRequired(Index);
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS()
	class DMaterialExpressionFeatureLevelSwitch : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFeatureLevelSwitch(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialNumericInput DefaultValue;
		DPROPERTY()
		FMaterialExpressionInput ES3_1;
		DPROPERTY()
		FMaterialExpressionInput SM5;
		DPROPERTY()
		FMaterialExpressionInput SM6;

#if DURIN_WITH_EDITOR
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Default", "ES3_1", "SM5", "SM6"});
		}

		auto IsInputConnectionRequired(int32 Index) const -> bool override
		{
			return Index == 0 && Super::IsInputConnectionRequired(Index);
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
