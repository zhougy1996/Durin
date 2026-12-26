#include "MaterialExpressionGraphBuilder.h"
#include "MaterialIRValidation.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialCustomOutput.h"
#include "MaterialShaderReload.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"

namespace Durin::MIR
{
	auto FEmitter::IsCompilingMaterial() const -> bool { return Builder.bCompileReachableOnly; }

	auto FEmitter::SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
		std::span<const std::optional<FValue>> Args) -> void
	{
		if (!Builder.Result.Diagnostics.empty()) return;
		const auto Families = GetMaterialCustomOutputs();
		const auto Family = std::ranges::find(Families, Definition.FunctionName, &FMaterialCustomOutputDefinition::FunctionName);
		if (Family == Families.end() || Family->Outputs.data() != Definition.Outputs.data()
			|| Family->Outputs.size() != Definition.Outputs.size())
			return Fail(std::format("Unregistered custom output definition for {}.", Definition.FunctionName));
		if (Definition.Outputs.size() != Args.size())
			return Fail(std::format("Invalid custom output arity for {}.", Definition.FunctionName));
		auto& IR = Builder.Result.IR;
		for (size_t Index = 0; Index < Args.size(); ++Index)
		{
			const auto& Slot = Definition.Outputs[Index];
			if (std::ranges::contains(IR.CustomOutputRoots, Slot.Id, &FModule::FAttributeRoot::AttributeID))
				return Fail(std::format("Duplicate custom output {}.", Definition.FunctionName));
			auto& Root = IR.GetCustomOutput(Slot.Id);
			if (!Args[Index]) continue;
			const auto* Value = Args[Index]->GetIndex();
			if (!Value || *Value >= IR.Nodes.size()) return Fail("Custom output requires an emitted numeric value.");
			const auto Actual = GetNode(*Value).GetSemantics();
			if (Actual.Type != Slot.Semantics.Type
				|| !MaterialStagesContain(Actual.Stages, Slot.Semantics.Stages))
				return Fail(std::format("{} requires {}.", Slot.Name, GetMaterialValueSemanticsName(Slot.Semantics)));
			Root.bExpression = true;
			Root.ExpressionIndex = *Value;
		}
	}

	auto FEmitter::Output(int32 Index, FValue Value) -> void
	{
		if (!Builder.Result.Diagnostics.empty()) return;
		if (Index < 0) return Fail("Expression Build registered a negative output index.");
		if (const auto* Node = Value.GetIndex(); Node && *Node >= Builder.Result.IR.Nodes.size())
			return Fail("Expression Build registered an invalid IR index.");
		if (!Builder.Values.try_emplace({Builder.CurrentExpressionId, Index}, std::move(Value)).second)
			Fail("Expression Build registered an output more than once.");
	}

	auto FEmitter::Resolve(const FMaterialExpressionInput& Input) -> FValue
	{
		return Builder.Resolve(Input);
	}

	auto FEmitter::InputDefaultFloat(const FMaterialExpressionInput& Input, float Default) -> uint32
	{
		if (!std::isfinite(Default)) return Builder.Fail("Numeric input default must be finite.");
		if (Input.IsConnected()) return ResolveIndex(Input);
		if (Input.OutputIndex != 0) return Builder.Fail("Disconnected numeric input has an output selector.");
		return Literal(std::span(&Default, 1));
	}

	// UE's numeric constructor pads wider vectors with zero and replicates scalars.
	auto FEmitter::CastNumericOperand(uint32 Value, EMaterialProgramValueType Width) -> uint32
	{
		using Type = EMaterialProgramValueType;

		const auto& Source = GetNode(Value);
		const auto SourceType = Source.ResultType;
		if (SourceType >= Width || SourceType == Type::Float || Width > Type::Float4)
			return ValidCast(Value, Width);
		std::vector<uint32> Components(static_cast<size_t>(Width) + 1, Constant(0.f));
		for (uint8 Lane = 0; Lane <= static_cast<uint8>(SourceType); ++Lane)
			Components[Lane] = Channel(Value, Lane);
		const auto Make = Width == Type::Float3 ? MIR::FInstruction{MIR::EComposite::MakeFloat3} : MIR::FInstruction{MIR::EComposite::MakeFloat4};
		return Emit({.Instruction = Make, .ResultType = Width, .Inputs = std::move(Components)});
	}

	auto FEmitter::Constant(float Value) -> uint32
	{
		return Literal(std::span(&Value, 1));
	}

	auto FEmitter::Channel(uint32 Value, uint8 Lane) -> uint32
	{
		return Emit({.Instruction = FSwizzle{1, {Lane}}, .Inputs = {Value}});
	}

	auto FEmitter::Vector2(uint32 X, uint32 Y) -> uint32
	{
		return Emit({.Instruction = EComposite::MakeFloat2, .ResultType = EMaterialProgramValueType::Float2, .Inputs = {X, Y}});
	}

	auto FEmitter::Vector3(uint32 X, uint32 Y, uint32 Z) -> uint32
	{
		return Emit({.Instruction = EComposite::MakeFloat3, .ResultType = EMaterialProgramValueType::Float3, .Inputs = {X, Y, Z}});
	}

	auto FEmitter::UVChannel(uint32 Index) -> uint32
	{
		return Emit({.Instruction = EExternal::UVChannel, .ResultType = EMaterialProgramValueType::Float2,
			.Inputs = {Constant(static_cast<float>(Index))}});
	}

	auto FEmitter::TransformDirection(uint32 Value, EMaterialCoordinateSpace From, EMaterialCoordinateSpace To) -> uint32
	{
		return Emit({.Instruction = FTransform{ETransform::TransformDirection, {From, To}},
			.ResultType = EMaterialProgramValueType::Float3, .Inputs = {Value}});
	}

	auto FEmitter::LerpWithScalarWeight(uint32 A, uint32 B, uint32 Alpha) -> uint32
	{
		if (A == InvalidIndex || B == InvalidIndex || Alpha == InvalidIndex) return InvalidIndex;
		if (GetNode(Alpha).ResultType != EMaterialProgramValueType::Float) return Builder.Fail("Lerp requires a scalar weight.");
		return Emit({.Instruction = FOperator{EOperator::Lerp}, .ResultType = GetNode(A).ResultType, .Inputs = {A, B, Alpha}});
	}

	auto FEmitter::UnaryArithmetic(EOperator Operation, uint32 Input) -> uint32
	{
		if (Input == InvalidIndex) return InvalidIndex;
		auto Type = GetNode(Input).ResultType;
		if (Type > EMaterialProgramValueType::Float4) return Builder.Fail("Unary arithmetic requires a numeric operand.");
		if (Operation == EOperator::Length) Type = EMaterialProgramValueType::Float;
		if (Operation == EOperator::DecodeNormalRG) Type = EMaterialProgramValueType::Float3;
		return Emit({.Instruction = FOperator{Operation}, .ResultType = Type, .Inputs = {Input}});
	}

	auto FEmitter::BinaryArithmetic(EOperator Operation, uint32 Left, uint32 Right) -> uint32
	{
		if (Left == InvalidIndex || Right == InvalidIndex) return InvalidIndex;
		const auto LeftType = GetNode(Left).ResultType;
		const auto RightType = GetNode(Right).ResultType;
		const auto Width = std::max(LeftType, RightType);
		using Type = EMaterialProgramValueType;
		if (Width > Type::Float4) return Builder.Fail("Binary arithmetic requires two numeric operands.");
		if (Operation == EOperator::Dot || Operation == EOperator::Cross)
		{
			const bool Cross = Operation == EOperator::Cross;
			if (Cross && LeftType != Type::Float3)
				return Builder.Fail("A vector product requires numeric inputs and Cross requires a Float3 first input.");
			return Emit({.Instruction = FOperator{Operation}, .ResultType = Cross ? Type::Float3 : Type::Float,
				.Inputs = {Left, CastNumericOperand(Right, LeftType)}});
		}
		return Emit({.Instruction = FOperator{Operation}, .ResultType = Width,
			.Inputs = {CastNumericOperand(Left, Width), CastNumericOperand(Right, Width)}});
	}

	auto FEmitter::TernaryArithmetic(EOperator Operation, uint32 A, uint32 B, uint32 C) -> uint32
	{
		if (A == InvalidIndex || B == InvalidIndex || C == InvalidIndex) return InvalidIndex;
		const auto ThirdType = GetNode(C).ResultType;
		const auto Width = std::max({GetNode(A).ResultType, GetNode(B).ResultType, ThirdType});
		if (Width > EMaterialProgramValueType::Float4) return Builder.Fail("Ternary arithmetic requires three numeric operands.");
		return Emit({.Instruction = FOperator{Operation}, .ResultType = Width,
			.Inputs = {CastNumericOperand(A, Width), CastNumericOperand(B, Width), CastNumericOperand(C, Width)}});
	}

	auto FEmitter::FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void
	{
		Builder.FunctionCall(Call);
	}

	auto FEmitter::CallShaderFunctionFile(std::string_view Source, FShaderFunction Signature,
		std::span<const uint32> Arguments) -> uint32
	{
		const auto Body = MaterialReload::LoadFunctionBody(Source);
		if (!Body) return Builder.Fail(Body.error());
		Signature.Body = *Body;
		return CallShaderFunction(FShaderFunctionCall(std::move(Signature)), Arguments);
	}

	auto FEmitter::CallShaderFunction(const FShaderFunctionCall& Function, std::span<const uint32> Arguments) -> uint32
	{
		if (!Function.IsValid()) return Builder.Fail("Invalid native material shader function.");
		return Emit({.Instruction = Function, .ResultType = Function.GetDefinition().Result.Type,
			.Inputs = std::vector<uint32>(Arguments.begin(), Arguments.end())});
	}

	auto FEmitter::ResolveIndex(const FMaterialExpressionInput& Input) -> uint32
	{
		const auto Value = Resolve(Input);
		if (Value.GetAttributes()) return Builder.Fail("Material attributes require a surface input or a property selection.");
		return Value.GetIndex() ? *Value.GetIndex() : Builder.Fail("A texture default may only be consumed by sampling or a function texture port.");
	}

	auto FEmitter::MatchesType(const FValue& Value, EMaterialProgramValueType Type) const -> bool
	{
		if (const auto* Texture = Value.GetTexture()) return Type == (Texture->Dimension == EMaterialTextureDimension::TextureCube
			? EMaterialProgramValueType::TextureCube : EMaterialProgramValueType::Texture2D);
		if (Value.GetAttributes()) return Type == EMaterialProgramValueType::MaterialAttributes;
		if (Value.GetStaticBool()) return Type == EMaterialProgramValueType::StaticBool;
		return Value.GetIndex() && *Value.GetIndex() < Builder.Result.IR.Nodes.size()
			&& Builder.Result.IR.Nodes[*Value.GetIndex()].ResultType == Type;
	}

	auto FEmitter::ValidCast(uint32 Code, EMaterialProgramValueType DestType) -> uint32
	{
		if (!Builder.Result.Diagnostics.empty()) return InvalidIndex;
		if (Code >= Builder.Result.IR.Nodes.size()) return Builder.Fail("ValidCast requires an emitted value.");
		const auto SourceType = GetNode(Code).ResultType;
		if (SourceType == DestType) return Code;
		if (!CanValidCast(SourceType, DestType)) return Builder.Fail("Expression input has an incompatible type.");
		if (SourceType == EMaterialProgramValueType::Float)
			return Emit({.Instruction = static_cast<EComposite>(static_cast<uint8>(EComposite::Splat2) + static_cast<uint8>(DestType) - 1), .ResultType = DestType, .Inputs = {Code}});
		FSwizzle Mask{.Length = static_cast<uint8>(static_cast<uint8>(DestType) + 1)};
		for (uint8 Lane = 0; Lane < Mask.Length; ++Lane) Mask.Components[Lane] = Lane;
		return Emit({.Instruction = Mask, .ResultType = DestType,
			.Inputs = {Code}});
	}

	auto FEmitter::TryValidCast(FValue Value, EMaterialProgramValueType DestType) -> FValue
	{
		if (const auto* Code = Value.GetIndex(); Code && *Code < Builder.Result.IR.Nodes.size()
			&& CanValidCast(GetNode(*Code).ResultType, DestType))
			return ValidCast(*Code, DestType);
		return Value;
	}

	auto FEmitter::MakeAttributes(FAttributes Values) -> FValue
	{
		if (!Builder.Result.Diagnostics.empty()) return InvalidIndex;
		const auto Fields = FMaterialAttributeDefinitionMap::GetDefinitions();
		if (Values.size() != Fields.size()) return Builder.Fail("Incomplete material attributes.");
		for (const auto& Field : Fields)
		{
			const auto Input = Values[uint32(Field.Property)];
			if (Input >= Builder.Result.IR.Nodes.size() || GetNode(Input).ResultType != Field.Semantics.Type)
				return Builder.Fail("Expression input has an incompatible type.");
			if (!MaterialStagesContain(GetNode(Input).LegalStages, Field.Semantics.Stages))
				return Builder.Fail("Material attribute has an incompatible evaluation stage.");
		}
		return FValue(Builder.Shared->Attributes.emplace_back(std::move(Values)));
	}

	auto FEmitter::ResolveAttributes(const FMaterialExpressionInput& Input) -> FValue
	{
		const auto Value = Resolve(Input);
		if (!Value.GetAttributes()) return Builder.Fail("Aggregate material output requires a Surface expression.");
		return Value;
	}

	auto FEmitter::AttributeDefaults(const FMaterialAttributeValues& Defaults) -> FValue
	{
		FAttributes Attributes;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto& Value = GetMaterialSurfaceOutputDefault(Defaults, Field.Property);
			const std::array Components{Value.X, Value.Y, Value.Z, Value.W};
			Attributes.push_back(Literal(std::span(Components).first(uint32(Field.Semantics.Type) + 1)));
		}
		return MakeAttributes(std::move(Attributes));
	}

	static auto TryFoldOperator(const FNode& Node, std::span<const FNode> Nodes) -> std::optional<FMaterialProgramLiteral>
	{
		const auto* Operator = std::get_if<FOperator>(&Node.Instruction);
		std::array<std::array<float, 4>, 3> Values{};
		if (!Operator || Node.Inputs.empty() || Node.Inputs.size() > Values.size()) return {};
		for (size_t Slot = 0; Slot < Node.Inputs.size(); ++Slot)
		{
			const auto& Input = Nodes[Node.Inputs[Slot]];
			const bool Splat = InRange(Input.Instruction, EComposite::Splat2, EComposite::Splat4);
			const auto& Source = Splat ? Nodes[Input.Inputs.front()] : Input;
			const auto* Constant = std::get_if<FConstant>(&Source.Instruction);
			if (!Constant) return {};
			const auto& V = Constant->Literal;
			if (Splat) Values[Slot].fill(V.X);
			else Values[Slot] = {V.X, V.Y, V.Z, V.W};
		}
		const auto& [X, Y, Z] = Values;
		const auto Width = static_cast<uint32>(Node.ResultType) + 1;
		const auto InputWidth = static_cast<uint32>(Nodes[Node.Inputs.front()].ResultType) + 1;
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

	auto FEmitter::Emit(FNode Node) -> uint32
	{
		auto& Result = Builder.Result;
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		const auto Signature = MaterialBuildPrivate::GetInstructionSignature(Node);
		if (!Node.HasValidInstruction() || !Signature)
			return Builder.Fail("Expression opcode, result width, or input count is invalid.");

		if (Result.IR.Nodes.size() >= MaterialFunctionMaxExpandedNodes
			|| Builder.Shared->LinkCount + Node.Inputs.size() > MaterialFunctionMaxExpandedLinks)
			return Builder.Fail("Expression Build exceeds the expanded IR node or link bound.");
		uint32 Depth;
		const auto Stages = MaterialBuildPrivate::ValidateInstruction(Node, *Signature, Result.IR.Nodes, Builder.Shared->Depths, Depth);
		if (!Stages) return Builder.Fail(Stages.error());
		Node.LegalStages = *Stages;
		if (Matches(Node.Instruction, EOperator::Normalize) && Node.ResultType == EMaterialProgramValueType::Float)
			return Constant(1.f);
		if (!Builder.ValidationMode)
		{
			if (const auto Folded = TryFoldOperator(Node, Result.IR.Nodes))
			{
				if (!std::isfinite(Folded->X) || !std::isfinite(Folded->Y) || !std::isfinite(Folded->Z) || !std::isfinite(Folded->W))
					return Builder.Fail("Expression constant folding encountered an invalid domain or non-finite result.");
				Node = {.Instruction = FConstant{*Folded}, .ResultType = Node.ResultType};
				Depth = 1;
			}
		}
		const auto Index = static_cast<uint32>(Result.IR.Nodes.size());
		Builder.Shared->LinkCount += static_cast<uint32>(Node.Inputs.size());
		Result.IR.Nodes.push_back(std::move(Node));
		Builder.Shared->Depths.push_back(Depth);
		Result.Sources.push_back({.ExpressionIndex = Index, .NodeId = Builder.CurrentExpressionId,
			.PortId = Builder.DiagnosticPort, .FunctionAssetPath = Builder.FunctionPath, .CallPath = Builder.CallPath});
		return Index;
	}

	auto FEmitter::Literal(std::span<const float> Components) -> uint32
	{
		if (Components.empty() || Components.size() > 4) return Builder.Fail("Numeric input requires a default of one to four components.");
		FMaterialProgramLiteral Literal;
		const std::array Targets{&Literal.X, &Literal.Y, &Literal.Z, &Literal.W};
		for (size_t Index = 0; Index < Components.size(); ++Index) *Targets[Index] = Components[Index];
		return Emit({.Instruction = FConstant{Literal},
			.ResultType = static_cast<EMaterialProgramValueType>(Components.size() - 1)});
	}

	auto FEmitter::Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension) -> uint32
	{
		auto& Result = Builder.Result;
		if (Name.IsNone()) return Builder.Fail("Parameter expression requires a name.");
		const auto Id = StringUtils::FoldAscii(Name.ToString());
		if (Dimension > EMaterialTextureDimension::TextureCube) return Builder.Fail("Texture parameter dimension is unsupported.");
		EMaterialProgramValueType ValueType;
		switch (Type)
		{
		case EMaterialParameterType::Scalar: ValueType = EMaterialProgramValueType::Float; break;
		case EMaterialParameterType::Vector2: ValueType = EMaterialProgramValueType::Float2; break;
		case EMaterialParameterType::Vector: ValueType = EMaterialProgramValueType::Float3; break;
		case EMaterialParameterType::Vector4: ValueType = EMaterialProgramValueType::Float4; break;
		case EMaterialParameterType::Texture: ValueType = Dimension == EMaterialTextureDimension::TextureCube ? EMaterialProgramValueType::TextureCube : EMaterialProgramValueType::Texture2D; break;
		default: return Builder.Fail("Parameter expression has an unsupported type.");
		}
		const auto Existing = std::ranges::find(Result.Parameters, Id, &FMaterialCompilerParameterDeclaration::Id);
		if (Existing != Result.Parameters.end() && (Existing->Type != Type || Existing->TextureDimension != Dimension)) return Builder.Fail("Parameter name has conflicting types.");
		if (Existing == Result.Parameters.end()) Result.Parameters.push_back({Id, Type, Dimension});
		if (Result.Parameters.size() > MaterialProgramMaxReferencedParameterCount) return Builder.Fail("Expression parameter count exceeds the bound.");
		return Emit({.Instruction = FParameter{Type == EMaterialParameterType::Texture ? EParameter::TextureParameter : EParameter::Parameter, Id},
			.ResultType = ValueType});
	}

	auto FEmitter::CollectionParameter(
		const DMaterialParameterCollection& Collection, FGuid ParameterId) -> uint32
	{
		auto& Result = Builder.Result;
		if (!ParameterId.IsValid())
			return Builder.Fail("Collection parameter expression refers to a missing declaration.");
		const auto* Declaration = Collection.FindDeclaration(ParameterId);
		if (!Declaration)
			return Builder.Fail("Collection parameter expression refers to a missing declaration.");
		auto Layout = Collection.BuildLayout();
		if (!Layout)
			return Builder.Fail("Collection parameter expression refers to an invalid collection schema.");
		const auto Existing = std::ranges::find(Result.Collections,
			Layout->CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
		if (Existing != Result.Collections.end() && !Existing->HasCompatibleSchema(*Layout))
			return Builder.Fail("Collection parameter expression refers to an invalid collection schema.");
		if (Existing == Result.Collections.end())
		{
			if (Result.Collections.size() >= MaterialParameterCollectionMaxPerMaterial)
				return Builder.Fail("A material closure may reference at most four parameter collections.");
			Result.Collections.push_back(std::move(*Layout));
		}
		EMaterialProgramValueType ValueType;
		switch (Declaration->Type)
		{
		case EMaterialParameterType::Scalar: ValueType = EMaterialProgramValueType::Float; break;
		case EMaterialParameterType::Vector2: ValueType = EMaterialProgramValueType::Float2; break;
		case EMaterialParameterType::Vector: ValueType = EMaterialProgramValueType::Float3; break;
		case EMaterialParameterType::Vector4: ValueType = EMaterialProgramValueType::Float4; break;
		default: return Builder.Fail("Collection parameter expression refers to an invalid collection schema.");
		}
		return Emit({.Instruction = FCollectionParameter{Collection.GetCollectionId(), ParameterId},
			.ResultType = ValueType});
	}

	auto FEmitter::ResolveNumericInput(const FMaterialNumericInput& Stored, uint32 DefaultWidth) -> uint32
	{
		if (Stored.Constant.empty() || Stored.Constant.size() > 4
			|| (DefaultWidth && Stored.Constant.size() != DefaultWidth)
			|| !std::ranges::all_of(Stored.Constant,
				[](float Value) { return std::isfinite(Value); }))
			return Builder.Fail("Retained numeric default has an invalid width or non-finite component.");
		if (!Stored.Connection.IsConnected()
			&& Stored.Connection.OutputIndex != 0)
			return Builder.Fail("Disconnected numeric input has an output selector.");
		if (Stored.Connection.IsConnected()) return ResolveNumericLink(Stored.Connection);
		constexpr std::array<float, 4> Zero{};
		return Literal(Stored.UseConstant ? std::span<const float>(Stored.Constant) : std::span(Zero).first(DefaultWidth ? DefaultWidth : 1));
	}

	auto FEmitter::ResolveOptionalChoice(const FMaterialExpressionInput& Input,
		const FMaterialNumericInput& DefaultValue) -> FValue
	{
		if (!Input.IsConnected())
		{
			if (Input.OutputIndex != 0)
				return Builder.Fail("Disconnected numeric input has an output selector.");
			return ResolveNumericInput(DefaultValue);
		}
		return ResolveNumericLink(Input);
	}

	auto FEmitter::ResolveNumericLink(const FMaterialExpressionInput& Input) -> uint32
	{
		const auto Value = ResolveIndex(Input);
		if (Value == InvalidIndex || GetNode(Value).ResultType > EMaterialProgramValueType::Float4) return Builder.Fail("Expression input has an incompatible type.");
		return Value;
	}

	auto FEmitter::StaticBool(FGuid DeclarationId, bool DefaultValue) -> FValue
	{
		if (!DeclarationId.IsValid()) return Builder.Fail("Parameter expression requires a valid parameter GUID.");
		return FStaticBoolReference{DeclarationId, DefaultValue};
	}

	auto FEmitter::StaticSwitch(const FMaterialExpressionInput& Condition,
		const FMaterialNumericInput& FalseValue,
		const FMaterialNumericInput& TrueValue) -> FValue
	{
		const auto Selector = Resolve(Condition);
		const auto* StaticBool = Selector.GetStaticBool();
		if (!StaticBool) return Builder.Fail("Expression input has an incompatible type.");
		bool bSelected = StaticBool->DefaultValue;
		if (const auto Found = std::ranges::find(Builder.Shared->Environment.StaticBools,
			StaticBool->DeclarationId, &FMaterialStaticBoolValue::DeclarationId);
			Found != Builder.Shared->Environment.StaticBools.end()) bSelected = Found->Value;
		if (Builder.ValidationMode)
		{
			const auto False = ResolveNumericInput(FalseValue);
			const auto True = ResolveNumericInput(TrueValue);
			return bSelected ? True : False;
		}
		return ResolveNumericInput(bSelected ? TrueValue : FalseValue);
	}

	auto FEmitter::QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
		const FMaterialExpressionInput& High) -> FValue
	{
		if (Builder.ValidationMode)
		{
			(void)ResolveNumericInput(DefaultValue);
			(void)ResolveOptionalChoice(Low, DefaultValue);
			(void)ResolveOptionalChoice(High, DefaultValue);
			if (!Builder.Result.Diagnostics.empty()) return InvalidIndex;
		}
		return ResolveOptionalChoice(Builder.Shared->Environment.Quality == EMaterialQualityLevel::Low ? Low : High,
			DefaultValue);
	}

	auto FEmitter::FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
		const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValue
	{
		if (Builder.ValidationMode)
		{
			(void)ResolveNumericInput(DefaultValue);
			(void)ResolveOptionalChoice(ES3_1, DefaultValue);
			(void)ResolveOptionalChoice(SM5, DefaultValue);
			(void)ResolveOptionalChoice(SM6, DefaultValue);
			if (!Builder.Result.Diagnostics.empty()) return InvalidIndex;
		}
		const auto& Selected = Builder.Shared->Environment.FeatureLevel == ERHIFeatureLevel::ES3_1 ? ES3_1
			: Builder.Shared->Environment.FeatureLevel == ERHIFeatureLevel::SM5 ? SM5 : SM6;
		return ResolveOptionalChoice(Selected, DefaultValue);
	}

	auto FEmitter::IsNormalTexture(FValue Value) const -> bool
	{
		if (const auto* Default = Value.GetTexture()) return Default->Fallback == EMaterialTextureFallback::FlatRGNormal;
		const auto* Index = Value.GetIndex();
		if (!Index || *Index >= Builder.Result.IR.Nodes.size()) return false;
		const auto& Node = GetNode(*Index);
		if (!MIR::Matches(Node.GetInstruction(), MIR::EParameter::TextureParameter)) return false;
		const auto Usage = Builder.Shared->TextureUsages.find(FName(std::get<FParameter>(Node.Instruction).Name));
		return Usage != Builder.Shared->TextureUsages.end() && Usage->second == ETextureUsage::Normal;
	}

	auto FEmitter::Fail(std::string Message, FGuid PortId) -> void
	{
		Builder.Fail(std::move(Message), PortId);
	}

	auto FEmitter::GetNode(uint32 Index) const -> const FNode&
	{
		return Builder.Result.IR.Nodes.at(Index);
	}

}
