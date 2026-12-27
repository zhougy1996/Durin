#include "MaterialExpressionGraphBuilder.h"
#include "MaterialIRValidation.h"
#include "MaterialInputFingerprint.h"
#include "MaterialIRBuilder.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialCustomOutput.h"
#include "MaterialShaderReload.h"
#include "Materials/MaterialExpressionIO.h"

namespace Durin::MIR
{

	auto FEmitter::SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
		std::span<const FMaterialExpressionInput> Inputs) -> void
	{
		if (!Builder.Result.Diagnostics.empty()) return;
		const auto Families = GetMaterialCustomOutputs();
		const auto Family = std::ranges::find(Families, Definition.FunctionName, &FMaterialCustomOutputDefinition::FunctionName);
		if (Family == Families.end() || Family->Outputs.data() != Definition.Outputs.data()
			|| Family->Outputs.size() != Definition.Outputs.size())
			return Fail(std::format("Unregistered custom output definition for {}.", Definition.FunctionName));
		if (Definition.Outputs.size() != Inputs.size())
			return Fail(std::format("Invalid custom output arity for {}.", Definition.FunctionName));
		auto& IR = Builder.Result.IR;
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
		{
			const auto& Slot = Definition.Outputs[Index];
			const auto& Input = Inputs[Index];
			const auto Value = Input.IsConnected() ? ResolveIndex(Input) : InvalidIndex;
			if (!Builder.Result.Diagnostics.empty()) return;
			if (Value == InvalidIndex && Input.OutputIndex != 0) return Fail("Disconnected custom output has an output selector.");
			if (std::ranges::contains(IR.GetCustomOutputRoots(), Slot.Id, &FModule::FAttributeRoot::AttributeID))
				return Fail(std::format("Duplicate custom output {}.", Definition.FunctionName));
			auto& Root = FModuleBuilder::CustomOutput(IR, Slot.Id);
			if (Value == InvalidIndex) continue;
			const auto Actual = GetValue(Value).GetSemantics();
			if (Actual.Type != Slot.Semantics.Type
				|| !MaterialStagesContain(Actual.Stages, Slot.Semantics.Stages))
				return Fail(std::format("{} requires {}.", Slot.Name, GetMaterialValueSemanticsName(Slot.Semantics)));
			Root.ExpressionIndex = Builder.BindRoot(Value);
			if (Root.ExpressionIndex == InvalidIndex) return;
			Root.bExpression = true;
		}
	}

	auto FEmitter::Output(int32 Index, FExpressionValue Value) -> void
	{
		if (Index >= 0 && Value.IsValid(Builder.Values.Count()))
			Builder.Context->Current->second.Outputs.insert_or_assign(Index, std::move(Value));
	}

	auto FEmitter::Resolve(const FMaterialExpressionInput& Input) -> FExpressionValue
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

		const auto& Source = GetValue(Value);
		const auto SourceType = Source.ResultType;
		if (SourceType >= Width || SourceType == Type::Float || Width > Type::Float4)
			return ValidCast(Value, Width);
		std::vector<uint32> Components(static_cast<size_t>(Width) + 1, Constant(0.f));
		for (uint8 Lane = 0; Lane <= static_cast<uint8>(SourceType); ++Lane)
			Components[Lane] = Channel(Value, Lane);
		const auto Make = Width == Type::Float3 ? MIR::EComposite::MakeFloat3 : MIR::EComposite::MakeFloat4;
		return Emit(Make, Width, std::move(Components));
	}

	auto FEmitter::Constant(float Value) -> uint32
	{
		return Literal(std::span(&Value, 1));
	}

	auto FEmitter::Channel(uint32 Value, uint8 Lane) -> uint32
	{
		return Emit(FSwizzle{1, {Lane}}, Durin::EMaterialProgramValueType::Float, {Value});
	}

	auto FEmitter::Vector2(uint32 X, uint32 Y) -> uint32
	{
		return Emit(EComposite::MakeFloat2, EMaterialProgramValueType::Float2, {X, Y});
	}

	auto FEmitter::Vector3(uint32 X, uint32 Y, uint32 Z) -> uint32
	{
		return Emit(EComposite::MakeFloat3, EMaterialProgramValueType::Float3, {X, Y, Z});
	}

	auto FEmitter::UVChannel(uint32 Index) -> uint32
	{
		return Emit(EExternal::UVChannel, EMaterialProgramValueType::Float2, {Constant(static_cast<float>(Index))});
	}

	auto FEmitter::TransformDirection(uint32 Value, EMaterialCoordinateSpace From, EMaterialCoordinateSpace To) -> uint32
	{
		return Emit(FTransform{ETransform::TransformDirection, {From, To}}, EMaterialProgramValueType::Float3, {Value});
	}

	auto FEmitter::LerpWithScalarWeight(uint32 A, uint32 B, uint32 Alpha) -> uint32
	{
		if (A == InvalidIndex || B == InvalidIndex || Alpha == InvalidIndex) return InvalidIndex;
		if (GetValue(Alpha).ResultType != EMaterialProgramValueType::Float) return Builder.Fail("Lerp requires a scalar weight.");
		return Emit(FOperator{EOperator::Lerp}, GetValue(A).ResultType, {A, B, Alpha});
	}

	auto FEmitter::UnaryArithmetic(EOperator Operation, uint32 Input) -> uint32
	{
		if (Input == InvalidIndex) return InvalidIndex;
		auto Type = GetValue(Input).ResultType;
		if (Type > EMaterialProgramValueType::Float4) return Builder.Fail("Unary arithmetic requires a numeric operand.");
		if (Operation == EOperator::Length) Type = EMaterialProgramValueType::Float;
		if (Operation == EOperator::DecodeNormalRG) Type = EMaterialProgramValueType::Float3;
		return Emit(FOperator{Operation}, Type, {Input});
	}

	auto FEmitter::BinaryArithmetic(EOperator Operation, uint32 Left, uint32 Right) -> uint32
	{
		if (Left == InvalidIndex || Right == InvalidIndex) return InvalidIndex;
		const auto LeftType = GetValue(Left).ResultType;
		const auto RightType = GetValue(Right).ResultType;
		const auto Width = std::max(LeftType, RightType);
		using Type = EMaterialProgramValueType;
		if (Width > Type::Float4) return Builder.Fail("Binary arithmetic requires two numeric operands.");
		if (Operation == EOperator::Dot || Operation == EOperator::Cross)
		{
			const bool Cross = Operation == EOperator::Cross;
			if (Cross && LeftType != Type::Float3)
				return Builder.Fail("A vector product requires numeric inputs and Cross requires a Float3 first input.");
			return Emit(FOperator{Operation}, Cross ? Type::Float3 : Type::Float, {Left, CastNumericOperand(Right, LeftType)});
		}
		return Emit(FOperator{Operation}, Width, {CastNumericOperand(Left, Width), CastNumericOperand(Right, Width)});
	}

	auto FEmitter::TernaryArithmetic(EOperator Operation, uint32 A, uint32 B, uint32 C) -> uint32
	{
		if (A == InvalidIndex || B == InvalidIndex || C == InvalidIndex) return InvalidIndex;
		const auto ThirdType = GetValue(C).ResultType;
		const auto Width = std::max({GetValue(A).ResultType, GetValue(B).ResultType, ThirdType});
		if (Width > EMaterialProgramValueType::Float4) return Builder.Fail("Ternary arithmetic requires three numeric operands.");
		return Emit(FOperator{Operation}, Width, {CastNumericOperand(A, Width), CastNumericOperand(B, Width), CastNumericOperand(C, Width)});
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
		return Emit(Function, Function.GetDefinition().Result.Type, Arguments);
	}

	auto FEmitter::ResolveIndex(const FMaterialExpressionInput& Input) -> uint32
	{
		const auto Index = Resolve(Input).GetIndex();
		if (Index == InvalidIndex) Fail("Expression input requires an emitted value.");
		return Index;
	}

	auto FEmitter::ValidCast(uint32 Code, EMaterialProgramValueType DestType) -> uint32
	{
		if (Code == InvalidIndex) return InvalidIndex;
		if (Code >= Builder.Values.Count()) return Builder.Fail("ValidCast requires an emitted value.");
		const auto SourceType = GetValue(Code).ResultType;
		if (SourceType == DestType) return Code;
		if (!CanValidCast(SourceType, DestType)) return Builder.Fail("Expression input has an incompatible type.");
		if (SourceType == EMaterialProgramValueType::Float)
			return Emit(static_cast<EComposite>(static_cast<uint8>(EComposite::Splat2) + static_cast<uint8>(DestType) - 1), DestType, {Code});
		FSwizzle Mask{.Length = static_cast<uint8>(static_cast<uint8>(DestType) + 1)};
		for (uint8 Lane = 0; Lane < Mask.Length; ++Lane) Mask.Components[Lane] = Lane;
		return Emit(Mask, DestType, {Code});
	}

	auto FEmitter::MakeAttributes(FAttributes Values) -> FExpressionValue
	{
		if (!Builder.Result.Diagnostics.empty()) return InvalidIndex;
		const auto Fields = FMaterialAttributeDefinitionMap::GetDefinitions();
		if (Values.size() != Fields.size()) return Builder.Fail("Incomplete material attributes.");
		for (const auto& Field : Fields)
		{
			const auto Input = Values[uint32(Field.Property)];
			if (Input >= Builder.Values.Count() || GetValue(Input).ResultType != Field.Semantics.Type)
				return Builder.Fail("Expression input has an incompatible type.");
			if (!MaterialStagesContain(GetValue(Input).LegalStages, Field.Semantics.Stages))
				return Builder.Fail("Material attribute has an incompatible evaluation stage.");
		}
		return FExpressionValue(Builder.AttributeValues.emplace_back(std::move(Values)));
	}

	auto FEmitter::ResolveAttributes(const FMaterialExpressionInput& Input) -> const FAttributes*
	{
		const auto* Fields = Resolve(Input).GetAttributes();
		if (!Fields) Fail("Aggregate material output requires a Surface expression.");
		return Fields;
	}

	auto FEmitter::AttributeDefaults(const FMaterialAttributeValues& Defaults) -> FExpressionValue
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

	static auto TryFoldOperator(const FValue& Node, const FValueList& Nodes) -> std::optional<FMaterialProgramLiteral>
	{
		const auto* Operator = Node.As<FOperator>();
		std::array<std::array<float, 4>, 3> Values{};
		if (!Operator || Node.GetUses().empty() || Node.GetUses().size() > Values.size()) return {};
		for (size_t Slot = 0; Slot < Node.GetUses().size(); ++Slot)
		{
			const auto& Input = Nodes[Node.GetUses()[Slot]];
			const bool Splat = InRange(Input.GetOperation(), EComposite::Splat2, EComposite::Splat4);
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

	static auto CanShare(const FValue& Value) -> bool
	{
		// Native shader functions have a pure numeric contract. Reads and explicit
		// interpolation boundaries require distinct evaluations by default.
		return MatchesAny(Value.GetOperation(), FConstant{}, EParameter::Parameter, FSwizzle{})
			|| Value.As<FOperator>() || Value.As<EComposite>() || Value.As<FShaderFunctionCall>();
	}

	auto FValueEmitter::Emit(FOperationView Operation, EMaterialProgramValueType Type, std::span<const uint32> Uses)
		-> std::expected<uint32, std::string>
	{
		if (Count() >= MaterialFunctionMaxExpandedNodes || Uses.size() > MaterialFunctionMaxExpandedLinks - Links)
			return std::unexpected("Expression Build exceeds the expanded IR node or link bound.");
		if (Uses.size() > MaterialProgramMaxNodeInputCount)
			return std::unexpected("Invalid material operand count.");
		const auto Depth = MaterialBuildPrivate::InputDepth(Uses, Count(), [&](uint32 I) { return Occurrences[I].Depth; });
		if (!Depth) return std::unexpected(Depth.error());
		Links += Uses.size();
		std::array<uint32, MaterialProgramMaxNodeInputCount> Indices;
		std::ranges::transform(Uses, Indices.begin(), [&](uint32 I) { return ValueIndex(I); });
		auto Pending = MakeValue(Operation, Type, std::span(Indices).first(Uses.size()));
		if (!Pending || !Pending->HasValidInstruction()) return std::unexpected("Invalid material operation or operand count.");
		const auto Signature = MaterialBuildPrivate::GetInstructionSignature(*Pending);
		if (!Signature) return std::unexpected("Expression opcode, result width, or input count is invalid.");
		const auto& Values = Module.GetValues();
		const auto Stages = MaterialBuildPrivate::ValidateInstruction(*Pending, *Signature, Values);
		if (!Stages) return std::unexpected(Stages.error());
		Pending->LegalStages = *Stages;
		if (auto Charge = MaterialBuildPrivate::ChargeInputText(*Pending, RemainingText); !Charge)
			return std::unexpected(Charge.error());

		if (*Stages == EMaterialEvaluationStage::Both && Matches(Operation, EOperator::Normalize) && Type == EMaterialProgramValueType::Float)
			Pending = MakeValue(FConstant{{1.f}}, Type);
		else if (const auto Folded = TryFoldOperator(*Pending, Values))
		{
			if (!std::isfinite(Folded->X) || !std::isfinite(Folded->Y) || !std::isfinite(Folded->Z) || !std::isfinite(Folded->W))
				return std::unexpected("Expression constant folding encountered an invalid domain or non-finite result.");
			Pending = MakeValue(FConstant{*Folded}, Type);
		}

		const auto Record = [&](uint32 Index) {
			const auto Handle = static_cast<uint32>(Count());
			Occurrences.push_back({Index, *Depth});
			return Handle;
		};
		if (CanShare(*Pending))
		{
			const auto Key = MaterialBuildPrivate::HashMaterialNode(*Pending);
			const auto [Begin, End] = Interned.equal_range(Key);
			for (auto It = Begin; It != End; ++It)
				if (Values[It->second] == *Pending) return Record(It->second);
			Interned.emplace(Key, static_cast<uint32>(Values.size()));
		}
		return Record(FModuleBuilder::Append(Module, std::move(Pending)));
	}

	auto FEmitter::Emit(FOperationView Operation, EMaterialProgramValueType Type, std::span<const uint32> Uses) -> uint32
	{
		if (!Builder.Result.Diagnostics.empty()) return InvalidIndex;
		auto Handle = Builder.Values.Emit(Operation, Type, Uses);
		return Handle ? *Handle : Builder.Fail(std::move(Handle.error()));
	}

	auto FEmitter::Literal(std::span<const float> Components) -> uint32
	{
		if (Components.empty() || Components.size() > 4) return Builder.Fail("Numeric input requires a default of one to four components.");
		FMaterialProgramLiteral Literal;
		const std::array Targets{&Literal.X, &Literal.Y, &Literal.Z, &Literal.W};
		for (size_t Index = 0; Index < Components.size(); ++Index) *Targets[Index] = Components[Index];
		return Emit(FConstant{Literal}, static_cast<EMaterialProgramValueType>(Components.size() - 1));
	}

	auto FEmitter::Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension) -> uint32
	{
		auto& Result = Builder.Result;
		if (Name.IsNone()) return Builder.Fail("Parameter expression requires a name.");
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
		const auto Handle = Emit(FParameter{Type == EMaterialParameterType::Texture ? EParameter::TextureParameter : EParameter::Parameter, Name.ToString()}, ValueType);
		if (Handle == InvalidIndex) return InvalidIndex;
		const auto& Id = GetValue(Handle).Get<FParameter>().GetId();
		const auto Existing = std::ranges::find(Result.Parameters, Id, &FMaterialCompilerParameterDeclaration::Id);
		if (Existing != Result.Parameters.end() && (Existing->Type != Type || Existing->TextureDimension != Dimension)) return Builder.Fail("Parameter name has conflicting types.");
		if (Existing == Result.Parameters.end()) Result.Parameters.push_back({Id, Type, Dimension});
		if (Result.Parameters.size() > MaterialProgramMaxReferencedParameterCount) return Builder.Fail("Expression parameter count exceeds the bound.");
		return Handle;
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
		return Emit(FCollectionParameter{Collection.GetCollectionId(), ParameterId}, ValueType);
	}

	auto FEmitter::ResolveNumericInput(const FMaterialNumericInput& Stored, uint32 DefaultWidth) -> uint32
	{
		if (Stored.Constant.empty() || Stored.Constant.size() > 4
			|| (DefaultWidth && Stored.Constant.size() != DefaultWidth)
			|| !std::ranges::all_of(Stored.Constant,
				[](float Value) { return std::isfinite(Value); }))
			return Builder.Fail("Retained numeric default has an invalid width or non-finite component.");
		if (Stored.Connection.IsConnected()) return ResolveIndex(Stored.Connection);
		if (Stored.Connection.OutputIndex != 0) return Builder.Fail("Disconnected numeric input has an output selector.");
		constexpr std::array<float, 4> Zero{};
		return Literal(Stored.UseConstant ? std::span<const float>(Stored.Constant) : std::span(Zero).first(DefaultWidth ? DefaultWidth : 1));
	}

	// Switches forward a value without emitting an instruction that would check its type.
	auto FEmitter::ResolveSwitchInput(const FMaterialNumericInput& DefaultValue,
		const FMaterialExpressionInput& Override) -> uint32
	{
		const auto Value = Override.IsConnected() || Override.OutputIndex != 0
			? ResolveIndex(Override) : ResolveNumericInput(DefaultValue);
		if (Value != InvalidIndex && GetValue(Value).ResultType > EMaterialProgramValueType::Float4)
			return Builder.Fail("Switch inputs must be numeric.");
		return Value;
	}

	auto FEmitter::StaticBool(FGuid DeclarationId, bool DefaultValue) -> FExpressionValue
	{
		if (!DeclarationId.IsValid()) return Builder.Fail("Parameter expression requires a valid parameter GUID.");
		const auto& Values = Builder.Environment.StaticBools;
		const auto Found = std::ranges::find(Values, DeclarationId, &FMaterialStaticBoolValue::DeclarationId);
		return Found == Values.end() ? DefaultValue : Found->Value;
	}

	auto FEmitter::StaticSwitch(const FMaterialExpressionInput& Condition,
		const FMaterialNumericInput& FalseValue,
		const FMaterialNumericInput& TrueValue) -> uint32
	{
		const auto Selector = Resolve(Condition);
		const auto* StaticBool = Selector.GetStaticBool();
		if (!StaticBool) return Builder.Fail("Expression input has an incompatible type.");
		return ResolveSwitchInput(*StaticBool ? TrueValue : FalseValue);
	}

	auto FEmitter::QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
		const FMaterialExpressionInput& High) -> uint32
	{
		const bool bLow = Builder.Environment.Quality == EMaterialQualityLevel::Low;
		return ResolveSwitchInput(DefaultValue, bLow ? Low : High);
	}

	auto FEmitter::FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
		const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> uint32
	{
		const auto Level = Builder.Environment.FeatureLevel;
		const auto& Selected = Level == ERHIFeatureLevel::ES3_1 ? ES3_1 : Level == ERHIFeatureLevel::SM5 ? SM5 : SM6;
		return ResolveSwitchInput(DefaultValue, Selected);
	}

	auto FEmitter::Fail(std::string Message) -> void
	{
		Builder.Fail(std::move(Message));
	}

	auto FEmitter::GetValue(uint32 Index) const -> const FValue&
	{
		return Builder.Values.GetValue(Index);
	}

}
