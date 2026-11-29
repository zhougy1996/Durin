#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialIR.h"

#include "MaterialExpressionVector.gen.h"

namespace Durin
{
	// Owns only the inputs and width required by Normalize.
	DCLASS()
	class DMaterialExpressionNormalize : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionNormalize(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Normalize}}, .Name = "Normalize",
				.Description = "Returns a unit-length vector or one for a scalar input.",
				.Category = "Math", .PaletteDefault = EMaterialProgramValueType::Float2};
		}
		auto GetAuthoredResultType() const -> const EMaterialProgramValueType* override { return &ResultType; }

		DPROPERTY()
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialExpressionInput VectorInput;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	DCLASS()
	class DMaterialExpressionDot : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionDot(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Dot}}, .Name = "Dot Product",
				.Description = "Returns the dot product using the width of A.",
				.Category = "Math"};
		}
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
	class DMaterialExpressionCross : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCross(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cross}}, .Name = "Cross Product",
				.Description = "Returns the cross product using a Float3 input A.",
				.Category = "Math"};
		}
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
	class DMaterialExpressionLength : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionLength(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Length}}, .Name = "Length",
				.Description = "Returns the magnitude of a scalar or vector.",
				.Category = "Math"};
		}
		DPROPERTY()
		FMaterialExpressionInput Input;
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	};

	DCLASS()
	class DMaterialExpressionDistance : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionDistance(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::Distance}}, .Name = "Distance",
				.Description = "Returns the distance between numeric values.",
				.Category = "Math"};
		}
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

	// Owns only the inputs and width required by MakeFloat2.
	DCLASS()
	class DMaterialExpressionMakeVector2 : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMakeVector2(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::EComposite::MakeFloat2}, .Name = "Make Vector",
				.Description = "Combines scalar inputs into a vector.",
				.Category = "Channels", .bShowInPalette = false};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"X", "Y"});
		}

		DPROPERTY()
		FMaterialNumericInput X;

		DPROPERTY()
		FMaterialNumericInput Y;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by MakeFloat3.
	DCLASS()
	class DMaterialExpressionMakeVector3 : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMakeVector3(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::EComposite::MakeFloat3}, .Name = "Make Vector",
				.Description = "Combines scalar inputs into a vector.",
				.Category = "Channels", .bShowInPalette = false};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"X", "Y", "Z"});
		}

		DPROPERTY()
		FMaterialNumericInput X;

		DPROPERTY()
		FMaterialNumericInput Y;

		DPROPERTY()
		FMaterialNumericInput Z;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by MakeFloat4.
	DCLASS()
	class DMaterialExpressionMakeVector4 : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMakeVector4(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::EComposite::MakeFloat4}, .Name = "Make Vector",
				.Description = "Combines scalar inputs into a vector.",
				.Category = "Channels", .bShowInPalette = false};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"X", "Y", "Z", "W"});
		}

		DPROPERTY()
		FMaterialNumericInput X;

		DPROPERTY()
		FMaterialNumericInput Y;

		DPROPERTY()
		FMaterialNumericInput Z;

		DPROPERTY()
		FMaterialNumericInput W;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by Splat2.
	DCLASS()
	class DMaterialExpressionSplat2 : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSplat2(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::EComposite::Splat2}, .Name = "Splat",
				.Description = "Replicates a scalar across vector components.",
				.Category = "Channels", .bShowInPalette = false};
		}

		DPROPERTY()
		FMaterialNumericInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by Splat3.
	DCLASS()
	class DMaterialExpressionSplat3 : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSplat3(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::EComposite::Splat3}, .Name = "Splat",
				.Description = "Replicates a scalar across vector components.",
				.Category = "Channels", .bShowInPalette = false};
		}

		DPROPERTY()
		FMaterialNumericInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by Splat4.
	DCLASS()
	class DMaterialExpressionSplat4 : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSplat4(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::EComposite::Splat4}, .Name = "Splat",
				.Description = "Replicates a scalar across vector components.",
				.Category = "Channels", .bShowInPalette = false};
		}

		DPROPERTY()
		FMaterialNumericInput Input;

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Owns only the inputs and width required by BlendNormalsRNM.
	DCLASS()
	class DMaterialExpressionBlendNormalsRNM : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionBlendNormalsRNM(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FOperator{MIR::EOperator::BlendNormalsRNM}}, .Name = "Blend Normals RNM",
				.Description = "Blends two tangent-space normals with RNM.",
				.Category = "Textures"};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"Base", "Detail"});
		}

		DPROPERTY()
		FMaterialNumericInput Base{3};

		DPROPERTY()
		FMaterialNumericInput Detail{3};

		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	// Concatenates numeric inputs; the output width follows their combined widths.
	DCLASS()
	class DMaterialExpressionAppendVector : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionAppendVector(const FObjectInitializer& Initializer) : Super(Initializer) {}

		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::EAuthoring::AppendVector}, .Name = "Append Vector",
				.Description = "Concatenates A and B; output width follows the inputs (up to four components).",
				.Category = "Channels", .PaletteDefault = EMaterialProgramValueType::Float2,
				.bHasInstanceShape = true};
		}
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			return GetNumericInputInfo(Index, {"A", "B"});
		}
		DPROPERTY()
		FMaterialExpressionInput A;
		DPROPERTY()
		FMaterialExpressionInput B;
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override;
		auto IsInputConnectionRequired(int32 Index) const -> bool override { return Index == 0; }
#endif
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;

	};

	DCLASS()
	class DMaterialExpressionComponentMask : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionComponentMask(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetCreationInfo() const -> FMaterialExpressionCreationInfo override
		{
			return {.Instruction = MIR::FInstruction{MIR::FSwizzle{}}, .Name = "Component Mask",
				.Description = "Selects channels in RGBA order.", .Category = "Channels",
				.PaletteDefault = EMaterialProgramValueType::Float, .SearchKeywords = "truncate", .bHasInstanceShape = true};
		}
		DPROPERTY()
		FMaterialExpressionInput Input;
		DPROPERTY()
		bool R = true;
		DPROPERTY()
		bool G = false;
		DPROPERTY()
		bool B = false;
		DPROPERTY()
		bool A = false;

		auto GetChannels() const -> std::array<bool, 4> { return {R, G, B, A}; }
		auto SetChannels(std::array<bool, 4> Channels) -> void
		{
			R = Channels[0]; G = Channels[1]; B = Channels[2]; A = Channels[3];
		}
		auto SelectFirstComponents(EMaterialProgramValueType Width) -> void
		{
			using Type = EMaterialProgramValueType;
			SetChannels({true, Width >= Type::Float2, Width >= Type::Float3, Width == Type::Float4});
		}
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
	protected:
		ENGINE_API auto GetNumericResultType(const MIR::FInstruction&) const -> std::optional<EMaterialProgramValueType> override;
	};

}
