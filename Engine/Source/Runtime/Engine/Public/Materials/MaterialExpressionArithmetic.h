#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionNumeric.h"

#include "MaterialExpressionArithmetic.gen.h"

namespace Durin
{
	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialExpressionBinaryArithmetic : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionBinaryArithmetic(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
	};

	DCLASS()
	class DMaterialExpressionAdd : public DMaterialExpressionBinaryArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionAdd(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput A;

		DPROPERTY()
		FMaterialExpressionInput B;

		DPROPERTY()
		float ConstA = 0.f;

		DPROPERTY()
		float ConstB = 1.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstA;
			if (Index == 1) return &ConstB;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionSubtract : public DMaterialExpressionBinaryArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSubtract(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput A;

		DPROPERTY()
		FMaterialExpressionInput B;

		DPROPERTY()
		float ConstA = 1.f;

		DPROPERTY()
		float ConstB = 1.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstA;
			if (Index == 1) return &ConstB;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionMultiply : public DMaterialExpressionBinaryArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMultiply(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput A;

		DPROPERTY()
		FMaterialExpressionInput B;

		DPROPERTY()
		float ConstA = 0.f;

		DPROPERTY()
		float ConstB = 1.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstA;
			if (Index == 1) return &ConstB;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionDivide : public DMaterialExpressionBinaryArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionDivide(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput A;

		DPROPERTY()
		FMaterialExpressionInput B;

		DPROPERTY()
		float ConstA = 1.f;

		DPROPERTY()
		float ConstB = 2.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstA;
			if (Index == 1) return &ConstB;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionMinimum : public DMaterialExpressionBinaryArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMinimum(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput A;

		DPROPERTY()
		FMaterialExpressionInput B;

		DPROPERTY()
		float ConstA = 0.f;

		DPROPERTY()
		float ConstB = 1.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstA;
			if (Index == 1) return &ConstB;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionMaximum : public DMaterialExpressionBinaryArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMaximum(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput A;

		DPROPERTY()
		FMaterialExpressionInput B;

		DPROPERTY()
		float ConstA = 0.f;

		DPROPERTY()
		float ConstB = 1.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstA;
			if (Index == 1) return &ConstB;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	// Owns only the inputs and width required by Negate.
	DCLASS()
	class DMaterialExpressionNegate : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionNegate(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialNumericInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	DCLASS()
	class DMaterialExpressionOneMinus : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionOneMinus(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput Input;

#if DURIN_WITH_EDITORONLY_DATA
		auto IsInputConnectionRequired(int32) const -> bool override { return false; }
#endif

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	DCLASS()
	class DMaterialExpressionAbsolute : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionAbsolute(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	DCLASS()
	class DMaterialExpressionSaturate : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSaturate(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionSine : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSine(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput Input;

		DPROPERTY()
		float Period = 1.f;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionCosine : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCosine(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;

		DPROPERTY()
		FMaterialExpressionInput Input;

		DPROPERTY()
		float Period = 1.f;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionPow : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionPow(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Base", "Exponent"});
		}
		DPROPERTY()
		FMaterialExpressionInput Base;
		DPROPERTY()
		FMaterialExpressionInput Exponent;

		DPROPERTY()
		float ConstExponent = 2.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 1) return &ConstExponent;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionSqrt : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSqrt(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionExp : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionExp(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionLog : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionLog(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionFloor : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFloor(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionCeil : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCeil(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionRound : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionRound(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionFrac : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFrac(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionFmod : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFmod(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		DPROPERTY()
		FMaterialExpressionInput A;
		DPROPERTY()
		FMaterialExpressionInput B;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionStep : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionStep(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Y", "X"});
		}
		DPROPERTY()
		FMaterialExpressionInput Y;
		DPROPERTY()
		FMaterialExpressionInput X;

		DPROPERTY()
		float ConstY = 0.f;

		DPROPERTY()
		float ConstX = 1.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstY;
			if (Index == 1) return &ConstX;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionSmoothStep : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSmoothStep(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Min", "Max", "Value"});
		}
		DPROPERTY()
		FMaterialExpressionInput Min;

		DPROPERTY()
		FMaterialExpressionInput Max;

		DPROPERTY()
		FMaterialExpressionInput Value;

		DPROPERTY()
		float ConstMin = 0.f;

		DPROPERTY()
		float ConstMax = 1.f;

		DPROPERTY()
		float ConstValue = 0.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstMin;
			if (Index == 1) return &ConstMax;
			if (Index == 2) return &ConstValue;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionSign : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSign(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionReflect : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionReflect(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Incident", "Normal"}, MaterialPins::Vector, false);
		}
		DPROPERTY()
		FMaterialNumericInput Incident;
		DPROPERTY()
		FMaterialNumericInput Normal;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DENUM()
	enum class EMaterialClampMode : uint8
	{
		Clamp, ClampMin, ClampMax
	};
	DCLASS()
	class DMaterialExpressionClamp : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionClamp(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			auto Info = GetNumericInputInfo(Index, {"Input", "Min", "Max"});
			Info.bActive = !(Index == 1 && ClampMode == EMaterialClampMode::ClampMax)
				&& !(Index == 2 && ClampMode == EMaterialClampMode::ClampMin);
			return Info;
		}

		DPROPERTY()
		FMaterialExpressionInput Input;

		DPROPERTY()
		FMaterialExpressionInput Min;

		DPROPERTY()
		FMaterialExpressionInput Max;

		DPROPERTY()
		EMaterialClampMode ClampMode = EMaterialClampMode::Clamp;

		DPROPERTY()
		float MinDefault = 0.f;

		DPROPERTY()
		float MaxDefault = 1.f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 1) return &MinDefault;
			if (Index == 2) return &MaxDefault;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionLerp : public DMaterialExpressionOperandArithmetic
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionLerp(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B", "Alpha"});
		}

		DPROPERTY()
		FMaterialExpressionInput A;

		DPROPERTY()
		FMaterialExpressionInput B;

		DPROPERTY()
		FMaterialExpressionInput Alpha;

		DPROPERTY()
		float ConstA = 0.f;

		DPROPERTY()
		float ConstB = 1.f;

		DPROPERTY()
		float ConstAlpha = .5f;

		using Super::GetScalarInputDefault;
		auto GetScalarInputDefault(int32 Index) const -> const float* override
		{
			if (Index == 0) return &ConstA;
			if (Index == 1) return &ConstB;
			if (Index == 2) return &ConstAlpha;
			return nullptr;
		}

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};
}
