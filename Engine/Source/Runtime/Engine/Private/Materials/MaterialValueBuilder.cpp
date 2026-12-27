#include "MaterialValueBuilder.h"
#include "MaterialIRValidation.h"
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

	static auto TryFoldOperator(const FValue& Node, const FValueList& Nodes) -> std::optional<FMaterialProgramLiteral>
	{
		const auto* Operator = Node.As<FOperator>();
		std::array<std::array<float, 4>, 3> Values{};
		if (!Operator || Node.GetUses().empty() || Node.GetUses().size() > Values.size()) return {};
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
		const auto Width = static_cast<uint32>(Node.ResultType) + 1;
		const auto InputWidth = static_cast<uint32>(Nodes[Node.GetUses().front()].ResultType) + 1;
		const auto Dot = [&](const auto& Left, const auto& Right) {
			float Sum = 0.f;
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane) Sum += Left[Lane] * Right[Lane];
			return Sum;
		};
		std::array<float, 4> Out{};
		switch (Operator->Op)
		{
		case EOperator::Dot: Out[0] = Dot(X, Y); break;
		case EOperator::Length: Out[0] = InputWidth == 1 ? std::abs(X[0]) : std::sqrt(Dot(X, X)); break;
		case EOperator::Distance:
		{
			auto Delta = X;
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane) Delta[Lane] -= Y[Lane];
			Out[0] = InputWidth == 1 ? std::abs(Delta[0]) : std::sqrt(Dot(Delta, Delta));
			break;
		}
		case EOperator::Cross:
			Out = {X[1] * Y[2] - X[2] * Y[1], X[2] * Y[0] - X[0] * Y[2], X[0] * Y[1] - X[1] * Y[0]};
			break;
		case EOperator::Reflect:
		{
			const float Scale = 2.f * Dot(Y, X);
			for (uint32 Lane = 0; Lane < Width; ++Lane) Out[Lane] = X[Lane] - Scale * Y[Lane];
			break;
		}
		default:
			for (uint32 Lane = 0; Lane < Width; ++Lane)
			{
				const float A = X[Lane], B = Y[Lane], C = Z[Lane];
				switch (Operator->Op)
				{
				case EOperator::Pow: Out[Lane] = A <= 2.980233e-8f ? 0.f : std::pow(A, B); break;
				case EOperator::Sqrt: Out[Lane] = std::sqrt(A); break;
				case EOperator::Exp: Out[Lane] = std::exp(A); break;
				case EOperator::Log: Out[Lane] = std::log(A); break;
				case EOperator::Floor: Out[Lane] = std::floor(A); break;
				case EOperator::Ceil: Out[Lane] = std::ceil(A); break;
				case EOperator::Round: Out[Lane] = std::floor(A + .5f); break;
				case EOperator::Frac: Out[Lane] = A - std::floor(A); break;
				case EOperator::Fmod: Out[Lane] = std::fmod(A, B); break;
				case EOperator::Step: Out[Lane] = A <= B ? 1.f : 0.f; break;
				case EOperator::SmoothStep:
				{
					const float T = std::clamp((C - A) / (B - A), 0.f, 1.f);
					Out[Lane] = T * T * (3.f - 2.f * T);
					break;
				}
				case EOperator::Sign: Out[Lane] = A > 0.f ? 1.f : A < 0.f ? -1.f : 0.f; break;
				default: return {};
				}
			}
		}
		return FMaterialProgramLiteral{Out[0], Out[1], Out[2], Out[3]};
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
			if (const auto Folded = TryFoldOperator(Value, Values))
			{
				if (!std::isfinite(Folded->X) || !std::isfinite(Folded->Y) || !std::isfinite(Folded->Z) || !std::isfinite(Folded->W))
					return std::unexpected("Expression constant folding encountered an invalid domain or non-finite result.");
				return Intern(FConstant{Value.ResultType, *Folded});
			}
		}
		return Intern(std::move(Value));
	}
}
