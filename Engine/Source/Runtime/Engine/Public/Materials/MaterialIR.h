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
		FParameter(EParameter InOp, std::string_view Name) : Op(InOp), Id(Name) {}
		EParameter Op;
		auto GetId() const -> const FMaterialFieldKey& { return Id; }
		auto GetName() const -> const std::string& { return *Id.GetName(); }
		auto operator==(const FParameter&) const -> bool = default;

	private:
		FMaterialFieldKey Id;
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
	// Native, pure numeric Slang functions only. The body uses arg0, arg1, ... and
	// can read declared pass resources. Project packed results with swizzles.
	struct FShaderFunction
	{
		FMaterialValueSemantics Result;
		std::vector<EMaterialProgramValueType> Parameters;
		std::string Body;
		auto operator==(const FShaderFunction&) const -> bool = default;
	};

	class FShaderFunctionCall
	{
	public:
		ENGINE_API explicit FShaderFunctionCall(FShaderFunction Definition);
		auto GetDefinition() const -> const FShaderFunction& { return Data->Function; }
		auto GetIdentity() const -> std::string_view { return Data ? std::string_view(Data->Identity) : std::string_view{}; }
		auto IsValid() const -> bool { return Data != nullptr; }
		auto operator==(const FShaderFunctionCall& Other) const -> bool
		{
			return Data == Other.Data || (Data && Other.Data && Data->Identity == Other.Data->Identity
				&& Data->Function == Other.Data->Function);
		}

	private:
		struct FData { FShaderFunction Function; std::string Identity; };
		std::shared_ptr<const FData> Data;
	};

	// Keep the payload, kind tag and exhaustive dispatch in one list.
#define DURIN_MIR_OPERATIONS(X) \
	X(Constant, FConstant) \
	X(Parameter, FParameter) \
	X(CollectionParameter, FCollectionParameter) \
	X(Operator, FOperator) \
	X(Composite, EComposite) \
	X(Swizzle, FSwizzle) \
	X(TextureRead, FTextureRead) \
	X(SceneTextureRead, FSceneTextureRead) \
	X(Transform, FTransform) \
	X(CustomDataRead, FCustomDataRead) \
	X(External, EExternal) \
	X(VertexInterpolator, FVertexInterpolator) \
	X(ShaderFunctionCall, FShaderFunctionCall)

	enum class EValueKind : uint8
	{
#define DURIN_MIR_KIND(Name, Type) Name,
		DURIN_MIR_OPERATIONS(DURIN_MIR_KIND)
#undef DURIN_MIR_KIND
	};

	// A non-owning operation argument. Values own the payload and return a view
	// for signature queries, fingerprinting and typed dispatch.
	class FOperationView
	{
	public:
#define DURIN_MIR_VIEW(Name, Type) FOperationView(const Type& Data) : Kind(EValueKind::Name), Address(&Data) {}
		DURIN_MIR_OPERATIONS(DURIN_MIR_VIEW)
#undef DURIN_MIR_VIEW

		auto GetKind() const -> EValueKind { return Kind; }

		template<class T>
		auto As() const -> const T*
		{
#define DURIN_MIR_CAST(Name, Type) if constexpr (std::same_as<T, Type>) return Kind == EValueKind::Name ? static_cast<const T*>(Address) : nullptr;
			DURIN_MIR_OPERATIONS(DURIN_MIR_CAST)
#undef DURIN_MIR_CAST
		}

		template<class F>
		decltype(auto) Visit(F&& Visitor) const
		{
			switch (Kind)
			{
#define DURIN_MIR_VISIT(Name, Type) case EValueKind::Name: return Visitor(*As<Type>());
				DURIN_MIR_OPERATIONS(DURIN_MIR_VISIT)
#undef DURIN_MIR_VISIT
			}
			std::unreachable();
		}

	private:
		EValueKind Kind;
		const void* Address;
	};
#undef DURIN_MIR_OPERATIONS

	// Selectors are scoped to the alternatives that carry them. External,
	// and composite instructions store their selector directly.
	template<class T>
	auto GetSelector(FOperationView Instruction) -> std::optional<T>
	{
		const auto From = [&]<class U>() -> std::optional<T> {
			if (const auto* TypedInstruction = Instruction.As<U>()) return TypedInstruction->Op;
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
			if (const auto* Value = Instruction.As<T>()) return *Value;
			return std::nullopt;
		}
	}

	template<class T>
	auto Matches(FOperationView Instruction, const T& Value) -> bool
	{
		if constexpr (std::is_enum_v<T>) return GetSelector<T>(Instruction) == Value;
		else if constexpr (requires { Value.Op; }) return Matches(Instruction, Value.Op);
		else return Instruction.As<T>() != nullptr;
	}

	template<class First, class... Rest>
	auto MatchesAny(const auto& Instruction, const First& FirstValue, const Rest&... RestValues) -> bool
	{
		return Matches(Instruction, FirstValue) || (Matches(Instruction, RestValues) || ...);
	}

	template<class T>
	auto InRange(FOperationView Instruction, T First, T Last) -> bool
	{
		const auto Value = GetSelector<T>(Instruction);
		return Value && *Value >= First && *Value <= Last;
	}

	// Edges are local ordinals into the owning module. Only earlier values can be used.
	class FValue
	{
	public:
		virtual ~FValue() = default;
		virtual auto GetOperation() const -> FOperationView = 0;
		virtual auto GetUses() const -> std::span<const uint32> { return {}; }
		virtual auto GetSize() const -> size_t = 0;
		auto GetKind() const -> EValueKind { return GetOperation().GetKind(); }
		template<class T> auto As() const -> const T* { return GetOperation().As<T>(); }
		template<class T> auto Get() const -> const T& { check(As<T>()); return *As<T>(); }

		EMaterialProgramValueType ResultType;
		EMaterialEvaluationStage LegalStages;

		auto GetSemantics() const -> FMaterialValueSemantics { return {ResultType, LegalStages}; }

		auto HasValidInstruction() const -> bool
		{
			if (const auto* Call = As<FShaderFunctionCall>()) return Call->IsValid();
			if (const auto* Read = As<FSceneTextureRead>())
				return IsValidMaterialSceneTextureRead(Read->SceneTextureId, Read->Filter)
					&& (Read->Op == ESceneTexture::SceneTexture
						|| (Read->Op == ESceneTexture::SceneDepth && Read->SceneTextureId == EMaterialSceneTextureId::SceneDepth));
			if (const auto* Read = As<FCustomDataRead>())
				return ResultType <= EMaterialProgramValueType::Float4
					&& Read->Index < 32 && static_cast<uint32>(ResultType) + 1 <= 32 - Read->Index;
			if (const auto* Read = As<FTextureRead>())
				return Read->Mode <= EMaterialTextureReadMode::Grad;
			return true;
		}

		auto operator==(const FValue& Other) const -> bool
		{
			return GetSemantics() == Other.GetSemantics() && std::ranges::equal(GetUses(), Other.GetUses())
				&& GetOperation().Visit([&]<class T>(const T& Data) {
					const auto* RHS = Other.As<T>();
					return RHS && *RHS == Data;
				});
		}

	protected:
		explicit FValue(FMaterialValueSemantics Result) : ResultType(Result.Type), LegalStages(Result.Stages) {}
	};

	class FInstruction : public FValue
	{
	public:
		auto GetUses() const -> std::span<const uint32> override = 0;
	protected:
		using FValue::FValue;
	};

	class FValueList
	{
	public:
		auto size() const -> size_t { return Storage->size(); }
		auto empty() const -> bool { return Storage->empty(); }
		auto operator[](size_t Index) const -> const FValue& { return *(*Storage)[Index]; }
		auto at(size_t Index) const -> const FValue& { return *Storage->at(Index); }
		auto back() const -> const FValue& { return *Storage->back(); }
		auto front() const -> const FValue& { return *Storage->front(); }
		auto View() const
		{
			return *Storage | std::views::transform([](const auto& Value) -> const FValue& { return *Value; });
		}
		auto operator==(const FValueList& Other) const -> bool { return std::ranges::equal(View(), Other.View()); }
	private:
		friend class FModuleBuilder;
		using FStorage = std::vector<std::shared_ptr<const FValue>>;
		std::shared_ptr<FStorage> Storage = std::make_shared<FStorage>();
		auto Edit() -> FStorage&
		{
			if (Storage.use_count() != 1) Storage = std::make_shared<FStorage>(*Storage);
			return *Storage;
		}
	};

	struct FModule
	{
		EMaterialDomain Domain = EMaterialDomain::Surface;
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
		auto GetValues() const -> const FValueList& { return Values; }
		auto GetAttributeRoots() const -> const std::vector<FAttributeRoot>& { return AttributeRoots; }
		auto GetCustomOutputRoots() const -> const std::vector<FAttributeRoot>& { return CustomOutputRoots; }

		auto GetRoots() const
		{
			using Span = std::span<const FAttributeRoot>;
			return std::array{Span(AttributeRoots), Span(CustomOutputRoots)} | std::views::join;
		}
		ENGINE_API auto GetCustomOutput(FGuid Id) const -> const FAttributeRoot&;
		ENGINE_API FModule();
		ENGINE_API auto GetAttribute(EMaterialProperty Property) const -> const FAttributeRoot&;

		auto operator==(const FModule&) const -> bool = default;

	private:
		friend class FModuleBuilder;
		FValueList Values;
		std::vector<FAttributeRoot> AttributeRoots;
		std::vector<FAttributeRoot> CustomOutputRoots;
		ENGINE_API auto EditCustomOutput(FGuid Id) -> FAttributeRoot&;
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
		MIR::FOperationView Opcode, EMaterialProgramValueType ResultType)
		-> std::optional<FMaterialProgramNodeSignature>;

	// Operands must include any casts inserted during authoring.
	ENGINE_API auto ResolveMaterialProgramNodeSemantics(
		MIR::FOperationView Opcode,
		EMaterialProgramValueType ResultType,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::optional<FMaterialValueSemantics>;
}
