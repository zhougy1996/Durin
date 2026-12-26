#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialInstructionKind.h"
#include "Materials/MaterialProgramTypes.h"

namespace Durin::MIR
{
	struct FSwizzle
	{
		uint8 Length = 0;
		std::array<uint8, 4> Components{};
		auto operator==(const FSwizzle&) const -> bool = default;
	};

	struct FConstant
	{
		FMaterialProgramLiteral Literal;
		auto operator==(const FConstant&) const -> bool = default;
	};
	struct FParameter
	{
		EParameter Op;
		std::string Name;
		auto operator==(const FParameter&) const -> bool = default;
	};
	struct FCollectionParameter
	{
		FGuid CollectionId;
		FGuid ParameterId;
		auto operator==(const FCollectionParameter&) const -> bool = default;
	};
	struct FOperator
	{
		EOperator Op;
		auto operator==(const FOperator&) const -> bool = default;
	};
	struct FTransform
	{
		ETransform Op;
		FMaterialTransformPayload Spaces;
		auto operator==(const FTransform&) const -> bool = default;
	};
	struct FCustomDataRead
	{
		uint32 Index = 0;
		ECustomData Op = ECustomData::PrimitiveCustomData;
		auto operator==(const FCustomDataRead&) const -> bool = default;
	};
	struct FTextureRead
	{
		EMaterialTextureReadMode Mode = EMaterialTextureReadMode::Implicit;
		ETexture Op = ETexture::TextureSample2D;
		bool bExplicitMode = true;
		auto operator==(const FTextureRead&) const -> bool = default;
	};
	struct FSceneTextureRead
	{
		EMaterialSceneTextureId SceneTextureId = EMaterialSceneTextureId::PostProcessInput0;
		EMaterialSceneTextureFilter Filter = EMaterialSceneTextureFilter::Linear;
		ESceneTexture Op = ESceneTexture::SceneTexture;
		auto operator==(const FSceneTextureRead&) const -> bool = default;
	};
	struct FVertexInterpolator
	{
		auto operator==(const FVertexInterpolator&) const -> bool = default;
	};
	struct FMakeMaterialAttributes
	{
		auto operator==(const FMakeMaterialAttributes&) const -> bool = default;
	};

	// Native, pure numeric Slang functions only. The body uses arg0, arg1, ... and
	// can read declared pass resources. Project packed results with swizzles.
	struct FShaderFunction
	{
		FMaterialValueSemantics Result;
		std::vector<EMaterialProgramValueType> Parameters;
		std::string Body;
	};

	class FShaderFunctionCall
	{
	public:
		ENGINE_API explicit FShaderFunctionCall(FShaderFunction Definition);
		auto GetDefinition() const -> const FShaderFunction& { return Data->Function; }
		auto GetIdentity() const -> std::string_view { return Data ? std::string_view(Data->Identity) : std::string_view{}; }
		auto IsValid() const -> bool { return Data != nullptr; }
		auto operator==(const FShaderFunctionCall& Other) const -> bool { return GetIdentity() == Other.GetIdentity(); }

	private:
		struct FData { FShaderFunction Function; std::string Identity; };
		std::shared_ptr<const FData> Data;
	};

	using FInstruction = std::variant<std::monostate, FConstant, FParameter,
		FCollectionParameter, FOperator, EComposite, FSwizzle, FTextureRead,
		FSceneTextureRead, FTransform, FCustomDataRead, EExternal,
		FVertexInterpolator, FMakeMaterialAttributes, EAuthoring, FShaderFunctionCall>;


	inline auto GetTextureReadMode(const FInstruction& Instruction) -> EMaterialTextureReadMode
	{
		const auto* Texture = std::get_if<FTextureRead>(&Instruction);
		return Texture ? Texture->Mode : EMaterialTextureReadMode::Implicit;
	}

	// Selectors are scoped to the alternatives that carry them. External,
	// composite, and authoring instructions store their selector directly.
	template<class T>
	auto GetSelector(const FInstruction& Instruction) -> std::optional<T>
	{
		const auto From = [&]<class U>() -> std::optional<T> {
			if (const auto* TypedInstruction = std::get_if<U>(&Instruction)) return TypedInstruction->Op;
			return std::nullopt;
		};
		if constexpr (std::same_as<T, EOperator>) return From.template operator()<FOperator>();
		else if constexpr (std::same_as<T, EParameter>) return From.template operator()<FParameter>();
		else if constexpr (std::same_as<T, ETexture>) return From.template operator()<FTextureRead>();
		else if constexpr (std::same_as<T, ESceneTexture>) return From.template operator()<FSceneTextureRead>();
		else if constexpr (std::same_as<T, ETransform>) return From.template operator()<FTransform>();
		else if constexpr (std::same_as<T, ECustomData>) return From.template operator()<FCustomDataRead>();
		else
		{
			if (const auto* Value = std::get_if<T>(&Instruction)) return *Value;
			return std::nullopt;
		}
	}

	template<class T>
	auto Matches(const FInstruction& Instruction, const T& Value) -> bool
	{
		if constexpr (std::is_enum_v<T>) return GetSelector<T>(Instruction) == Value;
		else if constexpr (requires { Value.Op; }) return Matches(Instruction, Value.Op);
		else return std::holds_alternative<T>(Instruction);
	}

	// Compares instruction types and family-local selectors without inspecting immediates.
	inline auto Matches(const FInstruction& Instruction, const FInstruction& Pattern) -> bool
	{
		return std::visit([&](const auto& Value) { return Matches(Instruction, Value); }, Pattern);
	}

	template<class T>
	auto Matches(const std::optional<FInstruction>& Instruction, const T& Value) -> bool
	{
		return Instruction && Matches(*Instruction, Value);
	}

	template<class First, class... Rest>
	auto MatchesAny(const auto& Instruction, const First& FirstValue, const Rest&... RestValues) -> bool
	{
		return Matches(Instruction, FirstValue) || (Matches(Instruction, RestValues) || ...);
	}

	template<class T>
	auto InRange(const FInstruction& Instruction, T First, T Last) -> bool
	{
		const auto Value = GetSelector<T>(Instruction);
		return Value && *Value >= First && *Value <= Last;
	}

	template<class T>
	auto InRange(const std::optional<FInstruction>& Instruction, T First, T Last) -> bool
	{
		return Instruction && InRange(*Instruction, First, Last);
	}

	struct FNode
	{
		FInstruction Instruction;
		EMaterialProgramValueType ResultType = EMaterialProgramValueType::Float;
		EMaterialEvaluationStage LegalStages = EMaterialEvaluationStage::Both;
		std::vector<uint32> Inputs;

		auto GetInstruction() const -> const FInstruction& { return Instruction; }
		auto GetLiteral() const -> FMaterialProgramLiteral
		{
			const auto* Value = std::get_if<FConstant>(&Instruction);
			return Value ? Value->Literal : FMaterialProgramLiteral{};
		}
		auto GetParameterName() const -> const std::string*
		{
			const auto* Parameter = std::get_if<FParameter>(&Instruction);
			return Parameter ? &Parameter->Name : nullptr;
		}
		auto GetParameterId() const -> FMaterialFieldKey
		{
			const auto* Name = GetParameterName();
			return Name ? FMaterialFieldKey(*Name) : FMaterialFieldKey{};
		}
		auto GetSwizzle() const -> FSwizzle
		{
			const auto* Value = std::get_if<FSwizzle>(&Instruction);
			return Value ? *Value : FSwizzle{};
		}
		auto GetCollectionParameter() const -> FCollectionParameter
		{
			const auto* Value = std::get_if<FCollectionParameter>(&Instruction);
			return Value ? *Value : FCollectionParameter{};
		}
		auto FindTransform() const -> const FMaterialTransformPayload*
		{
			const auto* Transform = std::get_if<FTransform>(&Instruction);
			return Transform ? &Transform->Spaces : nullptr;
		}
		auto GetTransform() const -> FMaterialTransformPayload
		{
			const auto* Transform = FindTransform();
			return Transform ? *Transform : FMaterialTransformPayload{};
		}
		auto GetTextureReadMode() const -> EMaterialTextureReadMode
		{
			const auto* Read = std::get_if<FTextureRead>(&Instruction);
			return Read ? Read->Mode : EMaterialTextureReadMode::Implicit;
		}
		auto GetSceneTextureRead() const -> FSceneTextureRead
		{
			const auto* Read = std::get_if<FSceneTextureRead>(&Instruction);
			return Read ? *Read : FSceneTextureRead{};
		}
		auto GetSemantics() const -> FMaterialValueSemantics
		{
			return {ResultType, LegalStages};
		}
		auto HasValidInstruction() const -> bool
		{
			if (const auto* Call = std::get_if<FShaderFunctionCall>(&Instruction)) return Call->IsValid();
			if (const auto* Read = std::get_if<FSceneTextureRead>(&Instruction))
				return IsValidMaterialSceneTextureRead(Read->SceneTextureId, Read->Filter)
					&& (Read->Op == ESceneTexture::SceneTexture
						|| (Read->Op == ESceneTexture::SceneDepth && Read->SceneTextureId == EMaterialSceneTextureId::SceneDepth));
			if (const auto* Read = std::get_if<FCustomDataRead>(&Instruction))
				return ResultType <= EMaterialProgramValueType::Float4
					&& Read->Index < 32 && static_cast<uint32>(ResultType) + 1 <= 32 - Read->Index;
			if (const auto* Read = std::get_if<FTextureRead>(&Instruction))
				return Read->Mode <= EMaterialTextureReadMode::Grad
					&& (Read->bExplicitMode || Read->Mode == EMaterialTextureReadMode::Implicit);
			return !std::holds_alternative<std::monostate>(Instruction);
		}

		auto operator==(const FNode&) const -> bool = default;
	};

	struct FModule
	{
		uint32 Version = MaterialProgramFormatVersion;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		std::vector<FNode> Nodes;
		struct FAttributeRoot
		{
			FGuid AttributeID;
			bool bExpression = false;
			uint32 ExpressionIndex = 0;
			EMaterialProgramValueType Type = EMaterialProgramValueType::Float;
			EMaterialEvaluationStage LegalStages = EMaterialEvaluationStage::Pixel;
			FMaterialProgramLiteral Literal;
			auto GetSemantics() const -> FMaterialValueSemantics
			{
				return {Type, LegalStages};
			}
			auto operator==(const FAttributeRoot&) const -> bool = default;
		};
		bool bAggregateAttributes = false;
		uint32 AggregateAttributesIndex = 0;
		std::vector<FAttributeRoot> AttributeRoots;
		std::vector<FAttributeRoot> CustomOutputRoots;
		auto GetRoots() const
		{
			using Span = std::span<const FAttributeRoot>;
			return std::array{Span(AttributeRoots), Span(CustomOutputRoots)} | std::views::join;
		}
		ENGINE_API auto GetCustomOutput(FGuid Id) -> FAttributeRoot&;
		ENGINE_API auto GetCustomOutput(FGuid Id) const -> const FAttributeRoot&;
		ENGINE_API FModule();
		ENGINE_API auto GetAttribute(EMaterialProperty Property) -> FAttributeRoot&;
		ENGINE_API auto GetAttribute(EMaterialProperty Property) const -> const FAttributeRoot&;

		auto operator==(const FModule&) const -> bool = default;
	};
}

namespace Durin
{
	// Describes base pin types only; literal, parameter, and swizzle payloads need validation.
	struct FMaterialProgramNodeSignature
	{
		std::array<std::span<const EMaterialProgramValueType>, MaterialProgramMaxNodeInputCount> Inputs{};
		uint8 InputCount = 0;
	};

	// Returns no signature for an unsupported instruction/result pair. Input spans have static lifetime.
	ENGINE_API auto GetMaterialProgramNodeSignature(
		const MIR::FInstruction& Opcode, EMaterialProgramValueType ResultType)
		-> std::optional<FMaterialProgramNodeSignature>;

	// Operands must include any casts inserted during authoring.
	ENGINE_API auto ResolveMaterialProgramNodeSemantics(
		const MIR::FInstruction& Opcode,
		EMaterialProgramValueType ResultType,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::optional<FMaterialValueSemantics>;

	ENGINE_API auto IsMaterialSamplingNode(const MIR::FInstruction& Opcode) -> bool;
	ENGINE_API auto GetMaterialSampleOutputs(const MIR::FInstruction& Opcode)
		-> std::span<const FMaterialSampleOutputDefinition>;
	ENGINE_API auto FindMaterialSampleOutput(const MIR::FInstruction& Opcode, int32 OutputIndex)
		-> const FMaterialSampleOutputDefinition*;

}
