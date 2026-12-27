#if DURIN_WITH_EDITOR
#include "MaterialValueBuilder.h"
#include "MaterialIRValidation.h"
#include "MaterialNumericOperations.h"
#include "Hash/CanonicalHash.h"

namespace Durin::MIR
{
	static auto HashMaterialNode(const FValue& Node) -> uint64
	{
		FXxHash128Builder Hash;
		const auto Add = [&]<class T>(T V) {
			if constexpr (std::same_as<T, float>) UpdateCanonicalHash(Hash, std::bit_cast<uint32>(V == 0.f ? 0.f : V));
			else if constexpr (std::same_as<T, FGuid>)
			{
				UpdateCanonicalHash(Hash, V.A);
				UpdateCanonicalHash(Hash, V.B);
				UpdateCanonicalHash(Hash, V.C);
				UpdateCanonicalHash(Hash, V.D);
			}
			else UpdateCanonicalHash(Hash, V);
		};
		Add(Node.GetKind());
		Add(Node.ResultType);
		Add(Node.LegalStages);
		Node.Visit([&]<class T>(const T& V) {
			if constexpr (requires { V.Op; }) Add(V.Op);
			if constexpr (std::same_as<T, FConstant>)
			{
				Add(V.Literal.X);
				if (Node.ResultType >= EMaterialProgramValueType::Float2) Add(V.Literal.Y);
				if (Node.ResultType >= EMaterialProgramValueType::Float3) Add(V.Literal.Z);
				if (Node.ResultType >= EMaterialProgramValueType::Float4) Add(V.Literal.W);
			}
			else if constexpr (std::same_as<T, FParameter>) UpdateCanonicalHashString(Hash, V.GetName());
			else if constexpr (std::same_as<T, FShaderFunctionCall>) UpdateCanonicalHashString(Hash, V.GetIdentity());
			else if constexpr (std::same_as<T, FCustomDataRead>) Add(V.Index);
			else if constexpr (std::same_as<T, FTextureRead>) Add(V.Mode);
			else if constexpr (std::same_as<T, FSceneTextureRead>) { Add(V.SceneTextureId); Add(V.Filter); }
			else if constexpr (std::same_as<T, FSwizzle>)
			{
				Add(V.Length);
				for (size_t I = 0; I < V.Length && I < V.Components.size(); ++I) Add(V.Components[I]);
			}
			else if constexpr (std::same_as<T, FCollectionParameter>) { Add(V.CollectionId); Add(V.ParameterId); }
			else if constexpr (std::same_as<T, FTransform>) { Add(V.Spaces.Source); Add(V.Spaces.Destination); }
			else static_assert(std::same_as<T, FOperator> || std::same_as<T, FVertexInterpolator>
				|| std::same_as<T, FComposite> || std::same_as<T, FExternal>);
		});
		for (const auto Operand : Node.GetUses()) Add(Operand);
		return Hash.Finalize().HashLow;
	}

	static auto TryFoldOperator(const FValue& Node, const FValueList& Nodes) -> std::expected<std::optional<FMaterialProgramLiteral>, std::string>
	{
		const auto* Operator = Node.As<FOperator>();
		std::array<MaterialNumeric::FLanes, 3> Values{};
		if (!Operator || !MaterialNumeric::Describe(Operator->Op).bFold) return {};
		for (size_t Slot = 0; Slot < Node.GetUses().size(); ++Slot)
		{
			const auto& Input = Nodes[Node.GetUses()[Slot]];
			const auto* Composite = Input.As<FComposite>();
			const bool Splat = Composite && Composite->Op >= EComposite::Splat2;
			const auto& Source = Splat ? Nodes[Input.GetUses().front()] : Input;
			const auto* Constant = Source.As<FConstant>();
			if (!Constant) return {};
			const auto& V = Constant->Literal;
			if (Splat) Values[Slot].fill(V.X);
			else Values[Slot] = {V.X, V.Y, V.Z, V.W};
		}
		const auto& [X, Y, Z] = Values;
		const auto InputWidth = static_cast<uint32>(Nodes[Node.GetUses().front()].ResultType) + 1;
		const auto Out = MaterialNumeric::FoldLiteral(Operator->Op, InputWidth, X, Y, Z);
		if (!Out)
			return std::unexpected("Expression constant folding encountered an invalid domain or non-finite result.");
		return FMaterialProgramLiteral{(*Out)[0], (*Out)[1], (*Out)[2], (*Out)[3]};
	}

	static auto IsOne(const FValue& Value, const FValueList& Values) -> bool
	{
		if (const auto* Composite = Value.As<FComposite>(); Composite && Composite->Op >= EComposite::Splat2)
			return IsOne(Values[Value.GetUses().front()], Values);
		const auto* Constant = Value.As<FConstant>();
		if (!Constant) return false;
		const auto& V = Constant->Literal;
		const std::array Lanes{V.X, V.Y, V.Z, V.W};
		return std::ranges::all_of(std::span(Lanes).first(static_cast<size_t>(Value.ResultType) + 1),
			[](float Lane) { return Lane == 1.f; });
	}

	static auto Simplify(const FValue& Node, const FValueList& Values) -> const FValue*
	{
		const auto Uses = Node.GetUses();
		if (const auto* Op = Node.As<FOperator>(); Op && Op->Op == EOperator::Multiply)
		{
			for (size_t I = 0; I < 2; ++I)
			{
				const auto& Other = Values[Uses[1 - I]];
				if (Other.GetSemantics() == Node.GetSemantics() && IsOne(Values[Uses[I]], Values))
					return &Other;
			}
		}
		if (const auto* Mask = Node.As<FSwizzle>())
		{
			const auto& Source = Values[Uses.front()];
			if (Source.GetSemantics() != Node.GetSemantics()) return nullptr;
			for (uint8 I = 0; I < Mask->Length; ++I)
				if (Mask->Components[I] != I) return nullptr;
			return &Source;
		}
		return nullptr;
	}

	auto FValueBuilder::Intern(FValue&& Value) -> std::expected<FValueRef, std::string>
	{
		// All current MIR operations are pure. Stage entry traversal scopes
		// evaluation, including derivatives and vertex-to-pixel crossings.
		const auto Key = HashMaterialNode(Value);
		const auto [Begin, End] = Interned.equal_range(Key);
		for (auto It = Begin; It != End; ++It)
			if (It->second->Equals(Value)) return It->second;
		const auto Depth = MaterialBuildPrivate::InputDepth(Value.GetUses(), Depths);
		if (!Depth) return std::unexpected(Depth.error());
		Depths.push_back(*Depth);
		const auto& Stored = Module.Append(std::move(Value));
		Interned.emplace(Key, &Stored);
		return &Stored;
	}

	auto FValueBuilder::Emit(FValue&& Value, std::span<const FValueRef> Inputs)
		-> std::expected<FValueRef, std::string>
	{
		if (Nodes >= MaterialFunctionMaxExpandedNodes || Inputs.size() > MaterialFunctionMaxExpandedLinks - Links)
			return std::unexpected("Expression Build exceeds the expanded IR node or link bound.");
		++Nodes;
		Links += Inputs.size();
		if (auto Charge = MaterialBuildPrivate::ChargeInputText(Value, RemainingText); !Charge)
			return std::unexpected(Charge.error());

		const auto& Values = Module.GetValues();
		std::array<uint32, MaterialProgramMaxNodeInputCount> Indices;
		if (Inputs.size() > Indices.size() || !Value.GetUses().empty())
			return std::unexpected("Material builder requires direct operand references.");
		for (size_t I = 0; I < Inputs.size(); ++I)
		{
			const auto Ref = Inputs[I];
			const auto Index = Ref ? Values.IndexOf(*Ref) : std::nullopt;
			if (!Index) return std::unexpected("Material IR inputs must refer to an earlier expression.");
			Indices[I] = *Index;
		}
		Value.Visit([&](auto& Node) {
			if constexpr (requires { Node.Arguments; })
				Node.Arguments = std::span<const uint32>(Indices).first(Inputs.size());
		});
		if (Value.GetUses().size() != Inputs.size()) return std::unexpected("Invalid material instruction arity.");
		const auto Stages = MaterialBuildPrivate::ValidateInstruction(Value, Values);
		if (!Stages) return std::unexpected(Stages.error());
		Value.LegalStages = *Stages;
		if (const auto* Result = Simplify(Value, Values)) return Result;

		if (*Stages == EMaterialEvaluationStage::Both)
		{
			const auto* Op = Value.As<FOperator>();
			if (Op && Op->Op == EOperator::Normalize && Value.ResultType == EMaterialProgramValueType::Float)
				return Intern(FConstant{Value.ResultType, {1.f}});
			const auto Folded = TryFoldOperator(Value, Values);
			if (!Folded) return std::unexpected(Folded.error());
			if (*Folded) return Intern(FConstant{Value.ResultType, **Folded});
		}
		return Intern(std::move(Value));
	}
}
#endif
