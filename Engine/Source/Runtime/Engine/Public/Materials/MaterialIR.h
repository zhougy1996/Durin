#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialInstructionKind.h"
#include "Materials/MaterialProgramTypes.h"

namespace Durin::MIR
{
	// Keep the stable fingerprint tags and exhaustive visitation in the same order.
#define DURIN_MIR_VALUES(X) \
	X(Constant) \
	X(Parameter) \
	X(CollectionParameter) \
	X(Operator) \
	X(Composite) \
	X(Swizzle) \
	X(TextureRead) \
	X(SceneTextureRead) \
	X(Transform) \
	X(CustomDataRead) \
	X(External) \
	X(VertexInterpolator) \
	X(ShaderFunctionCall)
	enum class EValueKind : uint8
	{
#define DURIN_MIR_KIND(Name) Name,
		DURIN_MIR_VALUES(DURIN_MIR_KIND)
#undef DURIN_MIR_KIND
	};

#define DURIN_MIR_DECLARE(Name) struct F##Name;
	DURIN_MIR_VALUES(DURIN_MIR_DECLARE)
#undef DURIN_MIR_DECLARE

	class FValue
	{
	public:
		virtual ~FValue() = default;
		auto GetKind() const -> EValueKind { return Tag; }
		template<class T> auto As() const -> const T*
		{
			return Tag == T::Kind ? static_cast<const T*>(this) : nullptr;
		}
		template<class T> auto Get() const -> const T&
		{
			const auto* Value = As<T>();
			check(Value);
			return *Value;
		}
		template<class Self, class F> decltype(auto) Visit(this Self& Value, F&& Visitor);
		auto GetUses() const -> std::span<const uint32>;
		auto Equals(const FValue& Other) const -> bool;
		auto GetSemantics() const -> FMaterialValueSemantics { return {ResultType, LegalStages}; }

		EMaterialProgramValueType ResultType;
		EMaterialEvaluationStage LegalStages;

	private:
		friend class FModuleBuilder;
		friend class FValueList;
		// Position is local to an arena and never participates in semantic identity.
		uint32 Ordinal = std::numeric_limits<uint32>::max();
		auto operator==(const FValue& Other) const -> bool
		{
			return Tag == Other.Tag && GetSemantics() == Other.GetSemantics();
		}
		FValue(const FValue&) = default;
		auto operator=(const FValue&) -> FValue& = default;
		friend class FInstruction;
#define DURIN_MIR_FRIEND(Name) friend struct F##Name;
		DURIN_MIR_VALUES(DURIN_MIR_FRIEND)
#undef DURIN_MIR_FRIEND
		FValue(EValueKind InKind, EMaterialProgramValueType Type, EMaterialEvaluationStage Stages)
			: ResultType(Type), LegalStages(Stages), Tag(InKind) {}
		EValueKind Tag;
	};

	class FInstruction : public FValue
	{
	private:
#define DURIN_MIR_FRIEND(Name) friend struct F##Name;
		DURIN_MIR_VALUES(DURIN_MIR_FRIEND)
#undef DURIN_MIR_FRIEND
		FInstruction(const FInstruction&) = default;
		auto operator=(const FInstruction&) -> FInstruction& = default;
		FInstruction(EValueKind InKind, EMaterialProgramValueType Type, EMaterialEvaluationStage Stages)
			: FValue(InKind, Type, Stages) {}
	};

	// Keep the supplied arity until signature validation.
	// Oversized lists are rejected without copying or exposing a truncated prefix.
	template<size_t Capacity>
	class TArguments
	{
	public:
		TArguments(std::initializer_list<uint32> Uses) : TArguments(std::span<const uint32>(Uses)) {}
		TArguments(std::span<const uint32> Uses)
		{
			if (Uses.size() > Capacity) return;
			Count = static_cast<uint8>(Uses.size());
			std::ranges::copy(Uses, Indices.begin());
		}
		auto IsValid() const -> bool { return Count <= Capacity; }
		auto View() const -> std::span<const uint32>
		{
			return std::span(Indices).first(IsValid() ? Count : 0);
		}
		auto operator==(const TArguments&) const -> bool = default;

	private:
		std::array<uint32, Capacity> Indices{};
		static_assert(Capacity <= MaterialProgramMaxNodeInputCount);
		uint8 Count = Capacity + 1;
	};

	struct FConstant final : FValue
	{
		static constexpr auto Kind = EValueKind::Constant;
		FConstant(EMaterialProgramValueType Type, FMaterialProgramLiteral InLiteral,
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FValue(Kind, Type, Stages), Literal(InLiteral)
		{
			if (Type < EMaterialProgramValueType::Float4) Literal.W = 0;
			if (Type < EMaterialProgramValueType::Float3) Literal.Z = 0;
			if (Type < EMaterialProgramValueType::Float2) Literal.Y = 0;
		}
		auto operator==(const FConstant&) const -> bool = default;
		FMaterialProgramLiteral Literal;
	};

	struct FParameter final : FValue
	{
		static constexpr auto Kind = EValueKind::Parameter;
		FParameter(EMaterialProgramValueType Type, EParameter InOp, std::string_view InName,
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FValue(Kind, Type, Stages), Op(InOp), Id(InName) {}
		auto operator==(const FParameter&) const -> bool = default;
		EParameter Op;
		auto GetId() const -> const FMaterialFieldKey& { return Id; }
		auto GetName() const -> const std::string& { return *Id.GetName(); }

	private:
		FMaterialFieldKey Id;
	};

	struct FCollectionParameter final : FValue
	{
		static constexpr auto Kind = EValueKind::CollectionParameter;
		FCollectionParameter(EMaterialProgramValueType Type, FGuid InCollectionId, FGuid InParameterId,
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FValue(Kind, Type, Stages), CollectionId(InCollectionId), ParameterId(InParameterId) {}
		auto operator==(const FCollectionParameter&) const -> bool = default;
		FGuid CollectionId;
		FGuid ParameterId;
	};

	struct FOperator final : FInstruction
	{
		static constexpr auto Kind = EValueKind::Operator;
		FOperator(EMaterialProgramValueType Type, EOperator InOp, TArguments<3> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), Op(InOp), Arguments(InArguments) {}
		auto operator==(const FOperator&) const -> bool = default;
		EOperator Op;
		TArguments<3> Arguments;
	};

	struct FComposite final : FInstruction
	{
		static constexpr auto Kind = EValueKind::Composite;
		FComposite(EMaterialProgramValueType Type, EComposite InOp, TArguments<4> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), Op(InOp), Arguments(InArguments) {}
		auto operator==(const FComposite&) const -> bool = default;
		EComposite Op;
		TArguments<4> Arguments;
	};

	struct FSwizzle final : FInstruction
	{
		static constexpr auto Kind = EValueKind::Swizzle;
		FSwizzle(EMaterialProgramValueType Type, uint8 InLength, std::array<uint8, 4> InComponents, TArguments<1> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), Length(InLength), Components(InComponents), Arguments(InArguments)
		{
			for (size_t I = Length; I < Components.size(); ++I) Components[I] = 0;
		}
		auto operator==(const FSwizzle&) const -> bool = default;
		uint8 Length;
		std::array<uint8, 4> Components;
		TArguments<1> Arguments;
	};

	struct FTextureRead final : FInstruction
	{
		static constexpr auto Kind = EValueKind::TextureRead;
		FTextureRead(EMaterialProgramValueType Type, EMaterialTextureReadMode InMode, ETexture InOp, TArguments<4> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), Mode(InMode), Op(InOp), Arguments(InArguments) {}
		auto operator==(const FTextureRead&) const -> bool = default;
		EMaterialTextureReadMode Mode;
		ETexture Op;
		TArguments<4> Arguments;
	};

	struct FSceneTextureRead final : FInstruction
	{
		static constexpr auto Kind = EValueKind::SceneTextureRead;
		FSceneTextureRead(EMaterialProgramValueType Type, EMaterialSceneTextureId InSceneTextureId, EMaterialSceneTextureFilter InFilter, ESceneTexture InOp, TArguments<1> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), SceneTextureId(InSceneTextureId), Filter(InFilter), Op(InOp), Arguments(InArguments) {}
		auto operator==(const FSceneTextureRead&) const -> bool = default;
		EMaterialSceneTextureId SceneTextureId;
		EMaterialSceneTextureFilter Filter;
		ESceneTexture Op;
		TArguments<1> Arguments;
	};

	struct FTransform final : FInstruction
	{
		static constexpr auto Kind = EValueKind::Transform;
		FTransform(EMaterialProgramValueType Type, ETransform InOp, FMaterialTransformPayload InSpaces, TArguments<1> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), Op(InOp), Spaces(InSpaces), Arguments(InArguments) {}
		auto operator==(const FTransform&) const -> bool = default;
		ETransform Op;
		FMaterialTransformPayload Spaces;
		TArguments<1> Arguments;
	};

	struct FCustomDataRead final : FValue
	{
		static constexpr auto Kind = EValueKind::CustomDataRead;
		FCustomDataRead(EMaterialProgramValueType Type, uint32 InIndex, ECustomData InOp,
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FValue(Kind, Type, Stages), Index(InIndex), Op(InOp) {}
		auto operator==(const FCustomDataRead&) const -> bool = default;
		uint32 Index;
		ECustomData Op;
	};

	struct FExternal final : FInstruction
	{
		static constexpr auto Kind = EValueKind::External;
		FExternal(EMaterialProgramValueType Type, EExternal InOp, TArguments<1> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), Op(InOp), Arguments(InArguments) {}
		auto operator==(const FExternal&) const -> bool = default;
		EExternal Op;
		TArguments<1> Arguments;
	};

	struct FVertexInterpolator final : FInstruction
	{
		static constexpr auto Kind = EValueKind::VertexInterpolator;
		FVertexInterpolator(EMaterialProgramValueType Type, TArguments<1> InArguments = {},
			EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both)
			: FInstruction(Kind, Type, Stages), Arguments(InArguments) {}
		auto operator==(const FVertexInterpolator&) const -> bool = default;
		TArguments<1> Arguments;
	};

	// Native, pure numeric Slang functions only. The body uses arg0, arg1, ... and
	// can read declared pass resources. Project packed results with swizzles.
	struct FShaderFunction
	{
		FMaterialValueSemantics Result;
		std::vector<EMaterialProgramValueType> Parameters;
		std::string Body;
		auto operator==(const FShaderFunction&) const -> bool = default;
	};

	struct FShaderFunctionCall final : FInstruction
	{
		static constexpr auto Kind = EValueKind::ShaderFunctionCall;
		ENGINE_API FShaderFunctionCall(FShaderFunction Definition, TArguments<MaterialProgramMaxNodeInputCount> InArguments = {});
		TArguments<MaterialProgramMaxNodeInputCount> Arguments;
		auto GetDefinition() const -> const FShaderFunction& { return Function; }
		auto GetIdentity() const -> std::string_view { return Identity; }
		auto IsValid() const -> bool { return !Identity.empty(); }
		auto operator==(const FShaderFunctionCall&) const -> bool = default;
		auto GetDynamicBytes() const -> size_t
		{
			return Function.Body.capacity() + Function.Parameters.capacity() * sizeof(EMaterialProgramValueType) + Identity.capacity();
		}

	private:
		FShaderFunction Function;
		std::string Identity;
	};

	template<class Self, class F>
	decltype(auto) FValue::Visit(this Self& Value, F&& Visitor)
	{
		using Base = std::conditional_t<std::is_const_v<Self>, const FValue, FValue>;
		Base& Node = Value;
		switch (Node.GetKind())
		{
#define DURIN_MIR_VISIT(Name) case EValueKind::Name: \
	return Visitor(static_cast<std::conditional_t<std::is_const_v<Self>, const F##Name, F##Name>&>(Node));
			DURIN_MIR_VALUES(DURIN_MIR_VISIT)
#undef DURIN_MIR_VISIT
		}
		std::unreachable();
	}
#undef DURIN_MIR_VALUES

	inline auto FValue::GetUses() const -> std::span<const uint32>
	{
		return Visit([]<class T>(const T& Node) -> std::span<const uint32> {
			if constexpr (std::derived_from<T, FInstruction>) return Node.Arguments.View();
			else return {};
		});
	}

	inline auto FValue::Equals(const FValue& Other) const -> bool
	{
		return Visit([&]<class T>(const T& Node) {
			const auto* RHS = Other.As<T>();
			return RHS && Node == *RHS;
		});
	}

	// Immutable once published. References survive growth. A local ordinal alone
	// cannot identify a value from another module.
	class FValueList
	{
	public:
		FValueList() = default;
		FValueList(const FValueList&) = delete;
		auto operator=(const FValueList&) -> FValueList& = delete;
		auto size() const -> size_t { return Values.size(); }
		auto empty() const -> bool { return Values.empty(); }
		auto operator[](size_t Index) const -> const FValue& { return *Values[Index]; }
		auto at(size_t Index) const -> const FValue& { return *Values.at(Index); }
		auto back() const -> const FValue& { return *Values.back(); }
		auto front() const -> const FValue& { return *Values.front(); }
		auto IndexOf(const FValue& Value) const -> std::optional<uint32>
		{
			if (Value.Ordinal >= size() || Values[Value.Ordinal] != &Value) return {};
			return Value.Ordinal;
		}
		auto View() const
		{
			return Values | std::views::transform([](const FValue* Value) -> const FValue& { return *Value; });
		}
	private:
		friend class FModuleBuilder;
		friend class FModule;
		std::vector<const FValue*> Values;
	};

	class FModule
	{
	public:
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
		ENGINE_API auto GetDomain() const -> EMaterialDomain;
		ENGINE_API auto GetValues() const -> const FValueList&;
		ENGINE_API auto GetAttributeRoots() const -> const std::vector<FAttributeRoot>&;
		ENGINE_API auto GetCustomOutputRoots() const -> const std::vector<FAttributeRoot>&;
		ENGINE_API auto GetRetainedBytes() const -> size_t;
		ENGINE_API auto GetArenaBlockCount() const -> size_t;

		auto GetRoots() const
		{
			using Span = std::span<const FAttributeRoot>;
			return std::array{Span(GetAttributeRoots()), Span(GetCustomOutputRoots())} | std::views::join;
		}
		ENGINE_API auto GetCustomOutput(FGuid Id) const -> const FAttributeRoot&;
		ENGINE_API FModule();
		ENGINE_API auto GetAttribute(EMaterialProperty Property) const -> const FAttributeRoot&;

	private:
		friend class FModuleBuilder;
		struct FStorage;
		explicit FModule(std::shared_ptr<const FStorage> InStorage) : Storage(std::move(InStorage)) {}
		std::shared_ptr<const FStorage> Storage;
	};
}

namespace Durin
{
	// Admissible operand types. Validation also checks values, references and stage compatibility.
	struct FMaterialProgramNodeSignature
	{
		std::array<std::span<const EMaterialProgramValueType>, MaterialProgramMaxNodeInputCount> Inputs{};
		uint8 InputCount = 0;
	};

	// Rejects unsupported kinds, metadata, result types and operand counts. Input spans have static lifetime.
	ENGINE_API auto GetMaterialProgramNodeSignature(
		const MIR::FValue& Instruction)
		-> std::optional<FMaterialProgramNodeSignature>;

	// Operands must include any casts inserted during authoring.
	ENGINE_API auto ResolveMaterialProgramNodeSemantics(
		const MIR::FValue& Instruction,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::expected<FMaterialValueSemantics, std::string>;
}
#endif
