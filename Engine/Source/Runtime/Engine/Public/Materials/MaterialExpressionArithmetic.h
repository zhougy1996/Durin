#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialIR.h"

#include "MaterialExpressionArithmetic.gen.h"

namespace Durin
{
	// Owns only the inputs and width required by Add.
	DCLASS()
	class DMaterialExpressionAdd : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionAdd(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, .Name = "Add",
				.Description = "Adds two values component by component.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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

	// Owns only the inputs and width required by Subtract.
	DCLASS()
	class DMaterialExpressionSubtract : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSubtract(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, .Name = "Subtract",
				.Description = "Subtracts the second value from the first.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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

	// Owns only the inputs and width required by Multiply.
	DCLASS()
	class DMaterialExpressionMultiply : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMultiply(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, .Name = "Multiply",
				.Description = "Multiplies two values component by component.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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

	// Owns only the inputs and width required by Divide.
	DCLASS()
	class DMaterialExpressionDivide : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionDivide(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Divide}}, .Name = "Divide",
				.Description = "Divides the first value by the second.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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

	// Owns only the inputs and width required by Minimum.
	DCLASS()
	class DMaterialExpressionMinimum : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMinimum(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Minimum}}, .Name = "Minimum",
				.Description = "Returns the component-wise minimum.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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

	// Owns only the inputs and width required by Maximum.
	DCLASS()
	class DMaterialExpressionMaximum : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMaximum(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Maximum}}, .Name = "Maximum",
				.Description = "Returns the component-wise maximum.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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
	class DMaterialExpressionNegate : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionNegate(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Negate}}, .Name = "Negate",
				.Description = "Reverses the sign of a value.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialNumericInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by OneMinus.
	DCLASS()
	class DMaterialExpressionOneMinus : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionOneMinus(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::OneMinus}}, .Name = "One Minus",
				.Description = "Subtracts a value from one.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialExpressionInput Input;

#if DURIN_WITH_EDITORONLY_DATA
		auto IsInputConnectionRequired(int32) const -> bool override { return false; }
#endif

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by Absolute.
	DCLASS()
	class DMaterialExpressionAbsolute : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionAbsolute(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Absolute}}, .Name = "Absolute",
				.Description = "Returns the absolute value.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialExpressionInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by Saturate.
	DCLASS()
	class DMaterialExpressionSaturate : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSaturate(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Saturate}}, .Name = "Saturate",
				.Description = "Clamps a value to the zero-to-one range.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialExpressionInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	// Owns only the inputs and width required by Sine.
	DCLASS()
	class DMaterialExpressionSine : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSine(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sine}}, .Name = "Sine",
				.Description = "Returns the component-wise sine. Period sets the input units per cycle. A nonpositive period uses radians.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialExpressionInput Input;

		DPROPERTY()
		float Period = 1.f;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	// Owns only the inputs and width required by Cosine.
	DCLASS()
	class DMaterialExpressionCosine : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCosine(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cosine}}, .Name = "Cosine",
				.Description = "Returns the component-wise cosine. Period sets the input units per cycle. A nonpositive period uses radians.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialExpressionInput Input;

		DPROPERTY()
		float Period = 1.f;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionPow : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionPow(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Pow}}, .Name = "Power",
				.Description = "Raises each base component to its exponent.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Base", "Exponent"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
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
	class DMaterialExpressionSqrt : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSqrt(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sqrt}}, .Name = "Square Root",
				.Description = "Returns the component-wise square root.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionExp : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionExp(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Exp}}, .Name = "Exponential",
				.Description = "Returns the component-wise natural exponential.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionLog : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionLog(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Log}}, .Name = "Natural Log",
				.Description = "Returns the component-wise natural logarithm.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionFloor : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFloor(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Floor}}, .Name = "Floor",
				.Description = "Rounds each component down.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionCeil : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCeil(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Ceil}}, .Name = "Ceil",
				.Description = "Rounds each component up.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionRound : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionRound(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Round}}, .Name = "Round",
				.Description = "Rounds each component to the nearest integer.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionFrac : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFrac(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Frac}}, .Name = "Fraction",
				.Description = "Returns each component's fractional part.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionFmod : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFmod(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Fmod}}, .Name = "Fmod",
				.Description = "Returns the component-wise floating-point remainder.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput A;
		DPROPERTY()
		FMaterialExpressionInput B;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionStep : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionStep(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Step}}, .Name = "Step",
				.Description = "Returns zero when X is below Y and one otherwise.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Y", "X"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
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
	class DMaterialExpressionSmoothStep : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSmoothStep(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::SmoothStep}}, .Name = "Smooth Step",
				.Description = "Returns smooth Hermite interpolation between Min and Max.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Min", "Max", "Value"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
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
	class DMaterialExpressionSign : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSign(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sign}}, .Name = "Sign",
				.Description = "Returns the sign of each component.",
				.Category = "Math"};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionReflect : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionReflect(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Reflect}}, .Name = "Reflect",
				.Description = "Reflects an incident vector around a normal of equal width.",
				.Category = "Math", .PaletteDefault = EMaterialProgramValueType::Float2};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Incident", "Normal"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }
		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float2;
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
	class DMaterialExpressionClamp : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionClamp(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Clamp}}, .Name = "Clamp",
				.Description = "Constrains a value between minimum and maximum inputs.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			auto Info = GetNumericInputInfo(Index, {"Input", "Min", "Max"});
			Info.bActive = !(Index == 1 && ClampMode == EMaterialClampMode::ClampMax)
				&& !(Index == 2 && ClampMode == EMaterialClampMode::ClampMin);
			return Info;
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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

	// Owns only the inputs and width required by Lerp.
	DCLASS()
	class DMaterialExpressionLerp : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionLerp(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Lerp}}, .Name = "Lerp",
				.Description = "Interpolates between two values.",
				.Category = "Math"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B", "Alpha"});
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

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
