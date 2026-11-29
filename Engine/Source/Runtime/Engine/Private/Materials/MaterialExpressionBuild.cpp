#include "DObject/Class.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "MaterialExpressionGraphBuilder.h"

#include "Threading/RunnableThread.h"
#include "Materials/MaterialFunctionInterface.h"

namespace Durin::MIR
{
	FGraphBuilder::FGraphBuilder(std::span<DMaterialExpression* const> Expressions,
		FBuildEnvironment Environment)
		: Impl(std::make_unique<FGraphBuilderImpl>(Expressions, std::move(Environment)))
	{
	}

	FGraphBuilder::~FGraphBuilder() = default;

	auto FGraphBuilder::Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult
	{
		return Impl->Finish(Roots);
	}

	auto FGraphBuilder::ValidateFunction(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult
	{
		return FGraphBuilderImpl::ValidateFunction(Expressions);
	}

	FGraphBuilderImpl::FGraphBuilderImpl(std::span<DMaterialExpression* const> InExpressions,
		FBuildEnvironment InEnvironment, bool bInCompileReachableOnly)
		: bCompileReachableOnly(bInCompileReachableOnly), Shared(std::make_shared<FSharedState>()), Result(Shared->Result), Depths(Shared->Depths),
		  LinkCount(Shared->LinkCount), Environment(std::move(InEnvironment))
	{
		Admit(InExpressions);
	}

	FGraphBuilderImpl::FGraphBuilderImpl(FGraphBuilderImpl& Parent,
		const FFunctionBody& Body, FGuid CallId)
		: bCompileReachableOnly(Parent.bCompileReachableOnly), Shared(Parent.Shared), Result(Shared->Result), Depths(Shared->Depths), LinkCount(Shared->LinkCount),
		  Environment(Parent.Environment), Signature(&Body.Signature), FunctionPath(Body.AssetPath), CallPath(Parent.CallPath)
	{
		CallPath.push_back(CallId);
		Admit(Body.Expressions);
	}

	auto FGraphBuilderImpl::Admit(std::span<DMaterialExpression* const> InExpressions) -> void
	{
		check(IsInGameThread());
		if (InExpressions.size() > MaterialProgramMaxNodeCount)
		{
			Fail("Expression collection exceeds the authored node bound.");
			return;
		}
		std::map<FGuid, FMaterialParameterDefinition> ParameterOwners;
		std::unordered_set<FName> ParameterNames;
		std::map<FGuid, std::pair<FName, bool>> StaticBoolDeclarations;
		std::unordered_map<FName, FGuid> StaticBoolNames;
		for (auto* Expression : InExpressions)
		{
			if (!IsValid(Expression) || !Expression->Id.IsValid()
				|| !Expressions.emplace(Expression->Id, Expression).second)
			{
				Fail("Expression collection contains a null owner, invalid GUID, or duplicate GUID.");
				return;
			}
			if (bCompileReachableOnly) continue;
			Expression->VisitStoredInputs([&](uint32 Index, FMaterialExpressionInput&) {
				const auto Input = Expression->GetNumericInputDefault(static_cast<int32>(Index));
				if (!Input) return;
				AuthoringCodeHash.UpdateValue(Input->UseConstant);
				AuthoringCodeHash.UpdateValue(static_cast<uint32>(Input->Constant.size()));
				for (float Value : Input->Constant) AuthoringCodeHash.UpdateValue(Value);
			});
			if (const auto* StaticBool = Cast<DMaterialExpressionStaticBool>(Expression))
			{
				AuthoringCodeHash.UpdateValue(StaticBool->DeclarationId);
				AuthoringCodeHash.Update(StaticBool->Name.ToString());
				AuthoringCodeHash.UpdateValue(StaticBool->DefaultValue);
				const auto Existing = StaticBoolDeclarations.find(StaticBool->DeclarationId);
				const auto ExistingName = StaticBoolNames.find(StaticBool->Name);
				if (!StaticBool->DeclarationId.IsValid() || StaticBool->Name.IsNone()
					|| (Existing == StaticBoolDeclarations.end()
						&& StaticBoolDeclarations.size() >= MaterialMaxStaticBoolDeclarations)
					|| (Existing != StaticBoolDeclarations.end()
						&& Existing->second != std::pair{StaticBool->Name, StaticBool->DefaultValue})
					|| (ExistingName != StaticBoolNames.end()
						&& ExistingName->second != StaticBool->DeclarationId))
				{
					Fail("Static bool declarations require unique valid GUIDs and names and are bounded to 32 per root.");
					return;
				}
				StaticBoolDeclarations.emplace(StaticBool->DeclarationId,
					std::pair{StaticBool->Name, StaticBool->DefaultValue});
				StaticBoolNames.emplace(StaticBool->Name, StaticBool->DeclarationId);
			}

			if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression);
				Parameter && (Signature || !Parameter->Metadata.Id.IsValid()))
			{
				Fail("Parameter expressions require valid parameter GUIDs and a material owner.");
				return;
			}
			AuthoredLinks += Expression->GetAuthoredInputCount();
			if (AuthoredLinks > MaterialProgramMaxLinkCount)
			{
				Fail("Expression collection exceeds the authored input/link bound.");
				return;
			}
			if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression))
			{
				const auto Definition = Parameter->GetParameterDefinition();
				const auto [Owner, bInserted] = ParameterOwners.emplace(Definition.Id, Definition);
				if ((!bInserted && Owner->second != Definition)
					|| (bInserted && !ParameterNames.insert(Definition.Name).second)
					|| !ValidateMaterialParameterDefinitions(std::span(&Definition, 1)))
				{
					Fail("Parameter expression metadata or default is invalid.");
					return;
				}
			}
		}
		if (ParameterOwners.size() > MaterialMaxParameterDefinitionCount)
		{
			Fail("Expression collection exceeds the parameter declaration bound.");
			return;
		}
		for (const auto& [Id, Definition] : ParameterOwners)
		{
			if (Definition.Type == EMaterialParameterType::Texture)
			{
				// Usage affects RGB sampling even through opaque authoring function calls.
				AuthoringCodeHash.UpdateValue(Id);
				AuthoringCodeHash.UpdateValue(Definition.TextureUsage);
			}
			if (Expressions.contains(Id))
			{
				Fail("Parameter identity must be distinct from expression identity.");
				return;
			}
		}
	}

	auto FGraphBuilderImpl::Fail(std::string Message, FGuid PortId) -> uint32
	{
		if (Result.Diagnostics.empty())
		{
			Result.Diagnostics.push_back({.LocationKind = EMaterialProgramDiagnosticLocationKind::Node,
				.NodeId = SourceStack.empty() ? FGuid{} : SourceStack.back(), .Message = std::move(Message),
				.PortId = PortId.IsValid() ? PortId : PortStack.empty() ? FGuid{} : PortStack.back(), .FunctionAssetPath = FunctionPath, .CallPath = CallPath});
		}
		return InvalidIndex;
	}

	auto FGraphBuilderImpl::ReportMissingOutput(const DMaterialExpression& Expression,
		const FMaterialExpressionInput& Input) -> void
	{
		if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(&Expression))
		{
			if (Input.OutputIndex < 0 || static_cast<size_t>(Input.OutputIndex) >= Call->FunctionOutputs.size())
				Fail("Function call output index is not bound.");
		}
		else if (Cast<DMaterialExpressionTextureSample2D>(&Expression) || Cast<DMaterialExpressionTextureSampleParameter2D>(&Expression))
		{
			const auto Opcode = Cast<DMaterialExpressionTextureSampleParameter2D>(&Expression)
				? MIR::FInstruction{MIR::EAuthoring::TextureSampleParameter2D} : MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}};
			if (!FindMaterialSampleOutput(Opcode, Input.OutputIndex)) Fail("Sample expression output selector is invalid.");
		}
		else if (const auto* Attributes = Cast<DMaterialExpressionGetMaterialAttributes>(&Expression))
		{
			const auto* Definition = std::in_range<uint8>(Input.OutputIndex)
				? FMaterialAttributeDefinitionMap::Find(static_cast<EMaterialProperty>(Input.OutputIndex)) : nullptr;
			if (!Definition || !Attributes->IsSelected(Definition->Property))
				Fail("Surface attribute output is not selected.");
		}
		else if (Input.OutputIndex != 0)
		{
			if (Cast<DMaterialExpressionFunctionInput>(&Expression)) Fail("Function input terminal has only its primary output.");
			else if (Cast<DMaterialExpressionFunctionOutput>(&Expression)) Fail("Function output terminal has only its primary output.");
			else Fail("Expression has only its primary output.");
		}
		// Keep existing selector diagnostics for known nodes. Registered outputs, including
		// those of new expression classes, are accepted without a central node-type schema.
		if (Result.Diagnostics.empty()) Fail("Expression Build did not register the requested output.", Input.GetOutputId());
	}

	auto FGraphBuilderImpl::BuildExpression(const DMaterialExpression& Expression) -> void
	{
		if (!Result.Diagnostics.empty() || Built.contains(Expression.Id)) return;
		if (Signature && Cast<DMaterialExpressionCustomOutput>(&Expression))
		{
			Fail("Functions cannot declare a custom material output.");
			return;
		}
		if (Active.size() >= MaterialProgramMaxDepth || !Active.insert(Expression.Id).second)
		{
			Fail("Expression inputs contain a cycle or exceed the traversal depth bound.");
			return;
		}
		SourceStack.push_back(Expression.Id);
		// Each recursive invocation has its own emitter; upstream builds cannot change its output owner.
		FEmitter Emitter(*this, Expression.Id);
		if (const auto* Parameter = Cast<DMaterialExpressionParameter>(&Expression))
		{
			const auto Definition = Parameter->GetParameterDefinition();
			if (Definition.Type == EMaterialParameterType::Texture)
				Shared->TextureUsages[Definition.Name] = Definition.TextureUsage;
		}
		Expression.Build(Emitter);
		SourceStack.pop_back();
		Active.erase(Expression.Id);
		if (Result.Diagnostics.empty()) Built.insert(Expression.Id);
	}

	auto FGraphBuilderImpl::Resolve(const FMaterialExpressionInput& Input) -> FValue
	{
		check(IsInGameThread());
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		const FGuid SourceId = Input.GetExpressionId();
		if (bValidateAuthoring)
		{
			AuthoringCodeHash.UpdateValue(SourceId);
			AuthoringCodeHash.UpdateValue(Input.OutputIndex);
		}
		const auto Found = Expressions.find(SourceId);
		if (Found == Expressions.end() || Found->second != Input.Expression.Get()) return Fail("Expression input is disconnected or refers to a missing expression.");
		// Do not expose a partially registered output while its expression is still building.
		BuildExpression(*Found->second);
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		const FOutputKey Key{SourceId, Input.OutputIndex};
		if (const auto Value = Values.find(Key); Value != Values.end()) return Value->second;
		SourceStack.push_back(SourceId);
		ReportMissingOutput(*Found->second, Input);
		SourceStack.pop_back();
		return InvalidIndex;
	}

	auto FGraphBuilderImpl::ResolveIndex(const FMaterialExpressionInput& Input) -> uint32
	{
		const auto Value = Resolve(Input);
		return Value.GetIndex() ? *Value.GetIndex() : Fail("A texture default may only be consumed by sampling or a function texture port.");
	}

	auto FGraphBuilderImpl::MatchesType(const FValue& Value, EMaterialProgramValueType Type) const -> bool
	{
		if (const auto* Texture = Value.GetTexture()) return Type == (Texture->Dimension == EMaterialTextureDimension::TextureCube
			? EMaterialProgramValueType::TextureCube : EMaterialProgramValueType::Texture2D);
		if (Value.GetStaticBool()) return Type == EMaterialProgramValueType::StaticBool;
		return Value.GetIndex() && *Value.GetIndex() < Result.IR.Nodes.size()
			&& Result.IR.Nodes[*Value.GetIndex()].ResultType == Type;
	}

	auto FGraphBuilderImpl::ValidCast(uint32 Code, EMaterialProgramValueType DestType) -> uint32
	{
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		if (Code >= Result.IR.Nodes.size()) return Fail("ValidCast requires an emitted value.");
		const auto SourceType = GetNode(Code).ResultType;
		if (SourceType == DestType) return Code;
		if (!CanValidCast(SourceType, DestType)) return Fail("Expression input has an incompatible type.");
		if (SourceType == EMaterialProgramValueType::Float)
			return Emit({.Instruction = static_cast<EComposite>(static_cast<uint8>(EComposite::Splat2) + static_cast<uint8>(DestType) - 1), .ResultType = DestType, .Inputs = {Code}});
		if (GetNode(Code).SpatialKind != EMaterialSpatialKind::None)
			return Fail("Use an explicit component mask to truncate a spatial value.");
		FSwizzle Mask{.Length = static_cast<uint8>(static_cast<uint8>(DestType) + 1)};
		for (uint8 Lane = 0; Lane < Mask.Length; ++Lane) Mask.Components[Lane] = Lane;
		return Emit({.Instruction = Mask, .ResultType = DestType,
			.Inputs = {Code}});
	}

	auto FGraphBuilderImpl::TryValidCast(FValue Value, EMaterialProgramValueType DestType) -> FValue
	{
		if (const auto* Code = Value.GetIndex(); Code && *Code < Result.IR.Nodes.size()
			&& CanValidCast(GetNode(*Code).ResultType, DestType))
			return ValidCast(*Code, DestType);
		return Value;
	}

	auto FGraphBuilderImpl::Attribute(uint32 Aggregate, EMaterialProperty Property) -> uint32
	{
		if (Aggregate == InvalidIndex) return InvalidIndex;
		const auto& Node = GetNode(Aggregate);
		const auto Slot = uint32(Property);
		if (!MIR::Matches(Node.GetInstruction(), MIR::FMakeMaterialAttributes{})
			|| Node.Inputs.size() != FMaterialAttributeDefinitionMap::GetDefinitions().size() || Slot >= Node.Inputs.size())
			return Fail("Material attribute selection requires a constructed surface and a numeric property.");
		return Node.Inputs[Slot];
	}

	auto FGraphBuilderImpl::AttributeLiteral(EMaterialProperty Property, const FMaterialProgramLiteral& Value) -> uint32
	{
		const std::array Components{Value.X, Value.Y, Value.Z, Value.W};
		const bool Normal = Property == EMaterialProperty::MP_Normal;
		return Literal(std::span(Components).first(uint32(GetMaterialSurfaceOutputType(Property)) + 1),
			Normal ? EMaterialSpatialKind::Normal : EMaterialSpatialKind::None,
			Normal ? EMaterialCoordinateSpace::Tangent : EMaterialCoordinateSpace::None);
	}

	auto FGraphBuilderImpl::Aggregate(uint32 Prototype, const FEmitter::FAttributeAssignment& Assignment) -> uint32
	{
		FNode Node{.Instruction = MIR::FMakeMaterialAttributes{}, .ResultType = EMaterialProgramValueType::MaterialAttributes};
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			uint32 Value = InvalidIndex;
			if (Prototype != InvalidIndex)
			{
				Value = Attribute(Prototype, Field.Property);
				if (Value == InvalidIndex) return InvalidIndex;
			}
			if (const auto Assigned = Assignment(Field.Property)) Value = *Assigned;
			else if (Prototype == InvalidIndex) Value = AttributeLiteral(Field.Property, Field.DefaultValue);
			if (Value == InvalidIndex) return InvalidIndex;
			Node.Inputs.push_back(Value);
		}
		return Emit(std::move(Node));
	}

	auto FGraphBuilderImpl::Emit(FNode Node) -> uint32
	{
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		const auto Signature = GetMaterialProgramNodeSignature(Node.GetInstruction(), Node.ResultType);
		if (!Node.HasValidInstruction() || !Signature || Node.Inputs.size() != Signature->InputCount)
			return Fail("Expression opcode, result width, or input count is invalid.");
		// Adapt authored fixed-width inputs before admitting strictly typed IR.
		// Width-inferred arithmetic only broadcasts scalars between differing widths.
		for (size_t Slot = 0; Slot < Node.Inputs.size(); ++Slot)
		{
			if (Signature->Inputs[Slot].size() == 1
				&& MaterialInputAllowsValidCast(Node.GetInstruction(), static_cast<uint32>(Slot)))
			{
				const auto Before = Node.Inputs[Slot];
				if (Before >= Result.IR.Nodes.size()) continue;
				const auto SourceType = GetNode(Before).ResultType;
				if (IsMaterialAdaptiveNumeric(Node.GetInstruction()) && SourceType != EMaterialProgramValueType::Float) continue;
				Node.Inputs[Slot] = *TryValidCast(Before, Signature->Inputs[Slot].front()).GetIndex();
				if (Node.Inputs[Slot] != Before && SourceType == EMaterialProgramValueType::Float
					&& (MIR::Matches(Node.GetInstruction(), MIR::EOperator::Multiply)
						|| MIR::Matches(Node.GetInstruction(), MIR::EOperator::Divide)))
					Node.ScalarBroadcastMask |= static_cast<uint8>(1u << Slot);
			}
		}
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		if (Result.IR.Nodes.size() >= MaterialFunctionMaxExpandedNodes
			|| LinkCount + Node.Inputs.size() > MaterialFunctionMaxExpandedLinks)
			return Fail("Expression Build exceeds the expanded IR node or link bound.", {});
		uint32 Depth = 1;
		for (size_t Slot = 0; Slot < Node.Inputs.size(); ++Slot)
		{
			const auto Input = Node.Inputs[Slot];
			const auto Accepted = Signature->Inputs[Slot];
			if (Input >= Result.IR.Nodes.size()
				|| !std::ranges::contains(Accepted, Result.IR.Nodes[Input].ResultType))
				return Fail("Expression input has an incompatible type.");
			Depth = std::max(Depth, Depths[Input] + 1);
		}
		if (Depth > MaterialProgramMaxDepth) return Fail("Expression Build exceeds the IR depth bound.");
		if (MIR::Matches(Node.GetInstruction(), MIR::FConstant{}))
		{
			const std::array Values{Node.GetLiteral().X, Node.GetLiteral().Y, Node.GetLiteral().Z, Node.GetLiteral().W};
			for (uint32 Index = 0; Index <= static_cast<uint32>(Node.ResultType); ++Index)
				if (!std::isfinite(Values[Index])) return Fail("Expression constant must be finite.");
		}
		if (MIR::Matches(Node.GetInstruction(), MIR::ETexture::TextureSampleCube))
		{
			const auto& Direction = Result.IR.Nodes[Node.Inputs[1]];
			const auto V = Direction.GetLiteral();
			if (MIR::Matches(Direction.GetInstruction(), MIR::FConstant{}) && V.X == 0 && V.Y == 0 && V.Z == 0)
				return Fail("TextureCube direction must be nonzero.");
		}
		if (MIR::Matches(Node.GetInstruction(), MIR::FSwizzle{}))
		{
			if (Node.GetSwizzle().Length != static_cast<uint32>(Node.ResultType) + 1)
				return Fail("Swizzle selection does not match its result width.");
			const std::array Mask{Node.GetSwizzle().Components[0], Node.GetSwizzle().Components[1], Node.GetSwizzle().Components[2], Node.GetSwizzle().Components[3]};
			for (uint8 Index = 0; Index < Node.GetSwizzle().Length; ++Index)
				if (Mask[Index] > static_cast<uint32>(Result.IR.Nodes[Node.Inputs[0]].ResultType))
					return Fail("Swizzle selection exceeds the source width.");
		}
		std::vector<FMaterialValueSemantics> InputSemantics;
		InputSemantics.reserve(Node.Inputs.size());
		for (const auto Input : Node.Inputs)
			InputSemantics.push_back(Result.IR.Nodes[Input].GetSemantics());
		for (size_t Slot = 0; Slot < InputSemantics.size(); ++Slot)
			if (Node.ScalarBroadcastMask & (1u << Slot))
				InputSemantics[Slot].Type = EMaterialProgramValueType::Float;
		const auto RequestedKind = Node.SpatialKind;
		const auto RequestedSpace = Node.CoordinateSpace;
		auto Semantics = ResolveMaterialProgramNodeSemantics(
			Node.GetInstruction(), Node.ResultType, InputSemantics);
		if (MIR::Matches(Node.GetInstruction(), MIR::FConstant{})
			&& Node.SpatialKind != EMaterialSpatialKind::None)
			Semantics = Node.GetSemantics();
		if (Semantics && MIR::Matches(Node.GetInstruction(), MIR::FSwizzle{}))
		{
			const auto& Input = InputSemantics.front();
			const auto Swizzle = Node.GetSwizzle();
			const bool bIdentity3 = Input.Type == EMaterialProgramValueType::Float3
				&& Swizzle.Length == 3 && Swizzle.Components[0] == 0
				&& Swizzle.Components[1] == 1 && Swizzle.Components[2] == 2;
			const bool bIdentity2 = Input.Type == EMaterialProgramValueType::Float2
				&& Swizzle.Length == 2 && Swizzle.Components[0] == 0
				&& Swizzle.Components[1] == 1;
			const bool bSelectXYZ = Input.Type >= EMaterialProgramValueType::Float3
				&& Input.Type <= EMaterialProgramValueType::Float4
				&& Swizzle.Length == 3 && Swizzle.Components[0] == 0
				&& Swizzle.Components[1] == 1 && Swizzle.Components[2] == 2;
			const bool bSelectXY = Input.Type >= EMaterialProgramValueType::Float2
				&& Input.Type <= EMaterialProgramValueType::Float4
				&& Swizzle.Length == 2 && Swizzle.Components[0] == 0
				&& Swizzle.Components[1] == 1;
			if ((bIdentity3 && Input.Kind != EMaterialSpatialKind::ScreenCoordinate)
				|| (bIdentity2 && Input.Kind == EMaterialSpatialKind::ScreenCoordinate))
				Semantics = FMaterialValueSemantics{Node.ResultType, Input.Stages,
					Input.Kind, Input.Space};
			if (RequestedKind != EMaterialSpatialKind::None
				|| RequestedSpace != EMaterialCoordinateSpace::None)
			{
				const bool bIdentityWidth = (bSelectXYZ && RequestedKind != EMaterialSpatialKind::ScreenCoordinate)
					|| (bSelectXY && RequestedKind == EMaterialSpatialKind::ScreenCoordinate);
				if (Input.Kind != EMaterialSpatialKind::None || !bIdentityWidth)
					return Fail("Expression input has an incompatible evaluation stage, spatial kind, or coordinate space.");
				Semantics = FMaterialValueSemantics{Node.ResultType, Input.Stages,
					RequestedKind, RequestedSpace};
			}
		}
		if (!Semantics || !IsValidMaterialValueSemantics(*Semantics))
			return Fail("Expression input has an incompatible evaluation stage, spatial kind, or coordinate space.");
		Node.LegalStages = Semantics->Stages;
		Node.SpatialKind = Semantics->Kind;
		Node.CoordinateSpace = Semantics->Space;
		if (MIR::Matches(Node.GetInstruction(), MIR::EOperator::Normalize) && Node.ResultType == EMaterialProgramValueType::Float)
		{
			constexpr float One = 1.f;
			return Literal(std::span(&One, 1));
		}
		const auto* Operator = std::get_if<FOperator>(&Node.Instruction);
		if (Operator && Operator->Op >= EOperator::Dot && Operator->Op <= EOperator::Reflect
			&& !bValidateAuthoring)
		{
			std::array<FMaterialProgramLiteral, 3> Values{};
			bool bAllConstant = true;
			for (size_t Slot = 0; Slot < Node.Inputs.size(); ++Slot)
			{
				const auto& InputNode = Result.IR.Nodes[Node.Inputs[Slot]];
				if (MIR::Matches(InputNode.GetInstruction(), MIR::FConstant{}))
					Values[Slot] = InputNode.GetLiteral();
				else if (MIR::InRange(InputNode.GetInstruction(), MIR::EComposite::Splat2, MIR::EComposite::Splat4)
					&& InputNode.Inputs.size() == 1
					&& MIR::Matches(Result.IR.Nodes[InputNode.Inputs[0]].GetInstruction(), MIR::FConstant{}))
				{
					const float Scalar = Result.IR.Nodes[InputNode.Inputs[0]].GetLiteral().X;
					Values[Slot] = {Scalar, Scalar, Scalar, Scalar};
				}
				else { bAllConstant = false; break; }
			}
			if (bAllConstant)
			{
				FMaterialProgramLiteral Folded;
				const std::array<float*, 4> Output{&Folded.X, &Folded.Y, &Folded.Z, &Folded.W};
				const auto Lane = [&](size_t Input, uint32 Component) -> float {
					const auto& V = Values[Input];
					return Component == 0 ? V.X : Component == 1 ? V.Y : Component == 2 ? V.Z : V.W;
				};
				const uint32 Width = static_cast<uint32>(Node.ResultType) + 1;
				const uint32 InputWidth = MIR::Matches(Node.GetInstruction(), MIR::EOperator::Dot)
					|| MIR::Matches(Node.GetInstruction(), MIR::EOperator::Length)
					|| MIR::Matches(Node.GetInstruction(), MIR::EOperator::Distance)
					? static_cast<uint32>(Result.IR.Nodes[Node.Inputs[0]].ResultType) + 1 : Width;
				for (uint32 Component = 0; Component < Width; ++Component)
				{
					const float A = Lane(0, Component), B = Lane(1, Component), C = Lane(2, Component);
					switch (Operator->Op)
					{
					case EOperator::Pow: *Output[Component] = A <= 2.980233e-8f ? 0.f : std::pow(A, B); break;
					case EOperator::Sqrt: *Output[Component] = std::sqrt(A); break;
					case EOperator::Exp: *Output[Component] = std::exp(A); break;
					case EOperator::Log: *Output[Component] = std::log(A); break;
					case EOperator::Floor: *Output[Component] = std::floor(A); break;
					case EOperator::Ceil: *Output[Component] = std::ceil(A); break;
					case EOperator::Round: *Output[Component] = std::floor(A + .5f); break;
					case EOperator::Frac: *Output[Component] = A - std::floor(A); break;
					case EOperator::Fmod: *Output[Component] = std::fmod(A, B); break;
					case EOperator::Step: *Output[Component] = A <= B ? 1.f : 0.f; break;
					case EOperator::SmoothStep:
					{
						const float T = std::clamp((C - A) / (B - A), 0.f, 1.f);
						*Output[Component] = T * T * (3.f - 2.f * T);
						break;
					}
					case EOperator::Sign: *Output[Component] = A > 0.f ? 1.f : A < 0.f ? -1.f : 0.f; break;
					default: break;
					}
				}
				const auto Dot = [&](size_t Left, size_t Right) {
					float Sum = 0.f;
					for (uint32 Component = 0; Component < InputWidth; ++Component)
						Sum += Lane(Left, Component) * Lane(Right, Component);
					return Sum;
				};
				if (Operator->Op == EOperator::Dot) Folded.X = Dot(0, 1);
				if (Operator->Op == EOperator::Length)
					Folded.X = InputWidth == 1 ? std::abs(Values[0].X) : std::sqrt(Dot(0, 0));
				if (Operator->Op == EOperator::Distance)
				{
					float Sum = 0.f;
					for (uint32 Component = 0; Component < InputWidth; ++Component)
					{
						const float Delta = Lane(0, Component) - Lane(1, Component);
						Sum += Delta * Delta;
					}
					Folded.X = InputWidth == 1 ? std::abs(Values[0].X - Values[1].X) : std::sqrt(Sum);
				}
				if (Operator->Op == EOperator::Cross)
					Folded = {Lane(0, 1) * Lane(1, 2) - Lane(0, 2) * Lane(1, 1),
						Lane(0, 2) * Lane(1, 0) - Lane(0, 0) * Lane(1, 2),
						Lane(0, 0) * Lane(1, 1) - Lane(0, 1) * Lane(1, 0)};
				if (Operator->Op == EOperator::Reflect)
				{
					const float Scale = 2.f * Dot(1, 0);
					for (uint32 Component = 0; Component < Width; ++Component)
						*Output[Component] = Lane(0, Component) - Scale * Lane(1, Component);
				}
				const std::array FoldedComponents{Folded.X, Folded.Y, Folded.Z, Folded.W};
				for (uint32 Component = 0; Component < Width; ++Component)
					if (!std::isfinite(FoldedComponents[Component]))
						return Fail("Expression constant folding encountered an invalid domain or non-finite result.");
				Node.Inputs.clear();
				Node.ScalarBroadcastMask = 0;
				Node.Instruction = FConstant{Folded};
				Depth = 1;
			}
		}
		const auto Index = static_cast<uint32>(Result.IR.Nodes.size());
		LinkCount += static_cast<uint32>(Node.Inputs.size());
		Result.IR.Nodes.push_back(std::move(Node));
		Depths.push_back(Depth);
		Result.Sources.push_back({.ExpressionIndex = Index, .NodeId = SourceStack.empty() ? FGuid{} : SourceStack.back(),
			.PortId = PortStack.empty() ? FGuid{} : PortStack.back(), .FunctionAssetPath = FunctionPath, .CallPath = CallPath});
		return Index;
	}

	auto FGraphBuilderImpl::Literal(std::span<const float> Components,
		EMaterialSpatialKind Kind, EMaterialCoordinateSpace Space) -> uint32
	{
		if (Components.empty() || Components.size() > 4) return Fail("Numeric input requires a default of one to four components.");
		FMaterialProgramLiteral Literal;
		const std::array Targets{&Literal.X, &Literal.Y, &Literal.Z, &Literal.W};
		for (size_t Index = 0; Index < Components.size(); ++Index) *Targets[Index] = Components[Index];
		return Emit({.Instruction = FConstant{Literal},
			.ResultType = static_cast<EMaterialProgramValueType>(Components.size() - 1),
			.SpatialKind = Kind, .CoordinateSpace = Space});
	}

	auto FGraphBuilderImpl::Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension) -> uint32
	{
		if (Name.IsNone()) return Fail("Parameter expression requires a name.");
		const auto Id = StringUtils::FoldAscii(Name.ToString());
		if (Dimension > EMaterialTextureDimension::TextureCube) return Fail("Texture parameter dimension is unsupported.");
		EMaterialProgramValueType ValueType;
		switch (Type)
		{
		case EMaterialParameterType::Scalar: ValueType = EMaterialProgramValueType::Float; break;
		case EMaterialParameterType::Vector2: ValueType = EMaterialProgramValueType::Float2; break;
		case EMaterialParameterType::Vector: ValueType = EMaterialProgramValueType::Float3; break;
		case EMaterialParameterType::Vector4: ValueType = EMaterialProgramValueType::Float4; break;
		case EMaterialParameterType::Texture: ValueType = Dimension == EMaterialTextureDimension::TextureCube ? EMaterialProgramValueType::TextureCube : EMaterialProgramValueType::Texture2D; break;
		default: return Fail("Parameter expression has an unsupported type.");
		}
		const auto Existing = std::ranges::find(Result.Parameters, Id, &FMaterialCompilerParameterDeclaration::Id);
		if (Existing != Result.Parameters.end() && (Existing->Type != Type || Existing->TextureDimension != Dimension)) return Fail("Parameter name has conflicting types.");
		if (Existing == Result.Parameters.end()) Result.Parameters.push_back({Id, Type, Dimension});
		if (Result.Parameters.size() > MaterialProgramMaxReferencedParameterCount) return Fail("Expression parameter count exceeds the bound.");
		return Emit({.Instruction = FParameter{Type == EMaterialParameterType::Texture ? EParameter::TextureParameter : EParameter::Parameter, Id},
			.ResultType = ValueType});
	}

	auto FGraphBuilderImpl::CollectionParameter(
		const DMaterialParameterCollection& Collection, FGuid ParameterId) -> uint32
	{
		if (!ParameterId.IsValid())
			return Fail("Collection parameter expression refers to a missing declaration.");
		const auto* Declaration = Collection.FindDeclaration(ParameterId);
		if (!Declaration)
			return Fail("Collection parameter expression refers to a missing declaration.");
		auto Layout = Collection.BuildLayout();
		if (!Layout)
			return Fail("Collection parameter expression refers to an invalid collection schema.");
		const auto Existing = std::ranges::find(Result.Collections,
			Layout->CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
		if (Existing != Result.Collections.end() && !Existing->HasCompatibleSchema(*Layout))
			return Fail("Collection parameter expression refers to an invalid collection schema.");
		if (Existing == Result.Collections.end())
		{
			if (Result.Collections.size() >= MaterialParameterCollectionMaxPerMaterial)
				return Fail("A material closure may reference at most four parameter collections.");
			Result.Collections.push_back(std::move(*Layout));
		}
		EMaterialProgramValueType ValueType;
		switch (Declaration->Type)
		{
		case EMaterialParameterType::Scalar: ValueType = EMaterialProgramValueType::Float; break;
		case EMaterialParameterType::Vector2: ValueType = EMaterialProgramValueType::Float2; break;
		case EMaterialParameterType::Vector: ValueType = EMaterialProgramValueType::Float3; break;
		case EMaterialParameterType::Vector4: ValueType = EMaterialProgramValueType::Float4; break;
		default: return Fail("Collection parameter expression refers to an invalid collection schema.");
		}
		return Emit({.Instruction = FCollectionParameter{Collection.GetCollectionId(), ParameterId},
			.ResultType = ValueType});
	}

	auto FGraphBuilderImpl::Numeric(FInstruction Instruction, EMaterialProgramValueType Type,
		std::span<const FMaterialNumericInputView> Inputs) -> uint32
	{
		const auto Opcode = Instruction;
		const auto Signature = GetMaterialProgramNodeSignature(Opcode, Type);
		if (!Signature || Inputs.size() != Signature->InputCount)
			return Fail("Numeric expression signature does not match its inputs.");
		FNode Node{.Instruction = std::move(Instruction), .ResultType = Type};
		for (size_t Slot = 0; Slot < Inputs.size(); ++Slot)
		{
			const bool bScalarDefault = IsMaterialAdaptiveNumeric(Opcode)
				&& Type > EMaterialProgramValueType::Float && Type <= EMaterialProgramValueType::Float4
				&& !(MIR::Matches(Opcode, MIR::EOperator::Lerp) && Slot == 2);
			const bool bBroadcast = bScalarDefault
				&& (!Inputs[Slot].Connection.IsConnected()
					|| (Inputs.size() > 1 && MaterialNumericInputAllowsScalarBroadcast(
						Opcode, static_cast<uint32>(Slot))));
			const auto& Stored = Inputs[Slot];
			const auto& Default = Stored.Constant;
			if (Default.empty()) return Fail("Retained numeric default has an invalid width or non-finite component.");
			{
				const auto Accepted = Signature->Inputs[Slot];
				if (Default.size() > 4 || (!std::ranges::contains(Accepted,
					static_cast<EMaterialProgramValueType>(Default.size() - 1)) && !(bScalarDefault && Default.size() == 1))
					|| !std::ranges::all_of(Default, [](float Value) { return std::isfinite(Value); }))
					return Fail("Retained numeric default has an invalid width or non-finite component.");
			}
			const auto& Input = Stored.Connection;
			if (!Input.IsConnected() && Input.OutputIndex != 0)
				return Fail("Disconnected numeric input has an output selector.");
			auto Index = Input.IsConnected() ? ResolveIndex(Input)
				: Literal(Stored.UseConstant ? Default : GetMaterialNumericInputFallback(Opcode, Type, Slot));
			if (bBroadcast && Index != InvalidIndex && GetNode(Index).ResultType == EMaterialProgramValueType::Float)
			{
				Index = ValidCast(Index, Type);
				if (MIR::Matches(Opcode, MIR::EOperator::Multiply)
					|| MIR::Matches(Opcode, MIR::EOperator::Divide))
					Node.ScalarBroadcastMask |= static_cast<uint8>(1u << Slot);
			}
			Node.Inputs.push_back(Index);
		}
		if ((MIR::Matches(Opcode, MIR::EOperator::Lerp) || MIR::Matches(Opcode, MIR::EOperator::BlendNormalsRNM))
			&& Type == EMaterialProgramValueType::Float3
			&& Node.Inputs[0] != InvalidIndex && Node.Inputs[1] != InvalidIndex)
		{
			for (size_t Slot = 0; Slot < 2; ++Slot)
			{
				const auto& Value = GetNode(Node.Inputs[Slot]);
				const auto& Peer = GetNode(Node.Inputs[1 - Slot]);
				if (Value.ResultType != Type || Value.SpatialKind != EMaterialSpatialKind::None
					|| Peer.SpatialKind != EMaterialSpatialKind::Normal) continue;
				// Type this use without changing a shared literal or parameter output.
				constexpr FSwizzle RGB{3, {0, 1, 2}};
				auto Source = Node.Inputs[Slot];
				if (MIR::Matches(Value.GetInstruction(), MIR::FSwizzle{}) && Value.GetSwizzle() == RGB
					&& (MIR::Matches(GetNode(Value.Inputs.front()).GetInstruction(), MIR::EParameter::Parameter)
						|| MIR::Matches(GetNode(Value.Inputs.front()).GetInstruction(), MIR::FConstant{})))
					Source = Value.Inputs.front();
				else if (!MIR::Matches(Value.GetInstruction(), MIR::FConstant{})) continue;
				Node.Inputs[Slot] = Emit({.Instruction = RGB, .ResultType = Type,
					.SpatialKind = Peer.SpatialKind, .CoordinateSpace = Peer.CoordinateSpace,
					.Inputs = {Source}});
				break;
			}
		}
		return Emit(std::move(Node));
	}

	auto FGraphBuilderImpl::Transform(ETransform Operation,
		const FMaterialNumericInput& Stored, EMaterialCoordinateSpace Source,
		EMaterialCoordinateSpace Destination) -> uint32
	{
		if (Operation > ETransform::TransformNormal)
			return Fail("Numeric expression signature does not match its inputs.");
		if (Stored.Constant.size() != 3
			|| !std::ranges::all_of(Stored.Constant,
				[](float Value) { return std::isfinite(Value); }))
			return Fail("Retained numeric default has an invalid width or non-finite component.");
		const auto& Input = Stored.Connection;
		if (!Input.IsConnected() && Input.OutputIndex != 0)
			return Fail("Disconnected numeric input has an output selector.");
		const auto Index = Input.IsConnected() ? ResolveIndex(Input)
			: Literal(Stored.UseConstant ? Stored.Constant
				: GetMaterialNumericInputFallback(FTransform{Operation, {}}, EMaterialProgramValueType::Float3, 0));
		if (Index == InvalidIndex) return InvalidIndex;
		return Emit({.Instruction = FTransform{Operation, {Source, Destination}}, .ResultType = EMaterialProgramValueType::Float3,
			.Inputs = {Index}});
	}

	auto FGraphBuilderImpl::ResolveNumericChoice(const FMaterialNumericInput& Stored,
		EMaterialProgramValueType Type) -> FValue
	{
		if (Type > EMaterialProgramValueType::Float4 || Stored.Constant.empty()
			|| Stored.Constant.size() > 4
			|| !std::ranges::all_of(Stored.Constant,
				[](float Value) { return std::isfinite(Value); }))
			return Fail("Retained numeric default has an invalid width or non-finite component.");
		const auto StoredType = static_cast<EMaterialProgramValueType>(Stored.Constant.size() - 1);
		if (StoredType != Type && StoredType != EMaterialProgramValueType::Float)
			return Fail("Expression input has an incompatible type.");
		if (!Stored.Connection.IsConnected()
			&& Stored.Connection.OutputIndex != 0)
			return Fail("Disconnected numeric input has an output selector.");
		FValue Value = Stored.Connection.IsConnected()
			? Resolve(Stored.Connection)
			: FValue(Literal(Stored.UseConstant ? Stored.Constant
				: std::vector<float>(static_cast<uint32>(Type) + 1, 0.f)));
		Value = TryValidCast(Value, Type);
		if (!MatchesType(Value, Type)) return Fail("Expression input has an incompatible type.");
		return Value;
	}

	auto FGraphBuilderImpl::ResolveOptionalChoice(const FMaterialExpressionInput& Input,
		const FMaterialNumericInput& DefaultValue, EMaterialProgramValueType Type) -> FValue
	{
		if (!Input.IsConnected())
		{
			if (Input.OutputIndex != 0)
				return Fail("Disconnected numeric input has an output selector.");
			return ResolveNumericChoice(DefaultValue, Type);
		}
		const auto Value = TryValidCast(Resolve(Input), Type);
		if (!MatchesType(Value, Type)) return Fail("Expression input has an incompatible type.");
		return Value;
	}

	auto FGraphBuilderImpl::StaticBool(FGuid DeclarationId, bool DefaultValue) -> FValue
	{
		if (!DeclarationId.IsValid()) return Fail("Parameter expression requires a valid parameter GUID.");
		return FStaticBoolReference{DeclarationId, DefaultValue};
	}

	auto FGraphBuilderImpl::StaticSwitch(const FMaterialExpressionInput& Condition,
		EMaterialProgramValueType Type, const FMaterialNumericInput& FalseValue,
		const FMaterialNumericInput& TrueValue) -> FValue
	{
		const auto Selector = Resolve(Condition);
		const auto* StaticBool = Selector.GetStaticBool();
		if (!StaticBool) return Fail("Expression input has an incompatible type.");
		bool bSelected = StaticBool->DefaultValue;
		if (const auto Found = std::ranges::find(Environment.StaticBools,
			StaticBool->DeclarationId, &FMaterialCompilerEnvironment::FStaticBoolValue::DeclarationId);
			Found != Environment.StaticBools.end()) bSelected = Found->Value;
		if (bValidateAuthoring)
		{
			const auto False = ResolveNumericChoice(FalseValue, Type);
			const auto True = ResolveNumericChoice(TrueValue, Type);
			return bSelected ? True : False;
		}
		return ResolveNumericChoice(bSelected ? TrueValue : FalseValue, Type);
	}

	auto FGraphBuilderImpl::QualitySwitch(EMaterialProgramValueType Type,
		const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
		const FMaterialExpressionInput& High) -> FValue
	{
		if (bValidateAuthoring)
		{
			(void)ResolveNumericChoice(DefaultValue, Type);
			(void)ResolveOptionalChoice(Low, DefaultValue, Type);
			(void)ResolveOptionalChoice(High, DefaultValue, Type);
			if (!Result.Diagnostics.empty()) return InvalidIndex;
		}
		return ResolveOptionalChoice(Environment.Quality == EMaterialQualityLevel::Low ? Low : High,
			DefaultValue, Type);
	}

	auto FGraphBuilderImpl::FeatureLevelSwitch(EMaterialProgramValueType Type,
		const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
		const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValue
	{
		if (bValidateAuthoring)
		{
			(void)ResolveNumericChoice(DefaultValue, Type);
			(void)ResolveOptionalChoice(ES3_1, DefaultValue, Type);
			(void)ResolveOptionalChoice(SM5, DefaultValue, Type);
			(void)ResolveOptionalChoice(SM6, DefaultValue, Type);
			if (!Result.Diagnostics.empty()) return InvalidIndex;
		}
		const auto& Selected = Environment.FeatureLevel == ERHIFeatureLevel::ES3_1 ? ES3_1
			: Environment.FeatureLevel == ERHIFeatureLevel::SM5 ? SM5 : SM6;
		return ResolveOptionalChoice(Selected, DefaultValue, Type);
	}

	auto FGraphBuilderImpl::Coordinates() -> uint32
	{
		const std::array Channel{0.f};
		return Emit({.Instruction = MIR::EExternal::UVChannel,
			.ResultType = EMaterialProgramValueType::Float2, .Inputs = {Literal(Channel)}});
	}

	auto FGraphBuilderImpl::BuildAllExpressions() -> void
	{
		for (const auto& [Id, Expression] : Expressions)
		{
			if (!Result.Diagnostics.empty()) return;
			BuildExpression(*Expression);
		}
	}

	auto FGraphBuilderImpl::Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult
	{
		if (Roots.size() > MaterialFunctionMaxOutputs) Fail("Expression root count exceeds the bound.");
		if (bValidateAuthoring) BuildAllExpressions();
		if (Result.Diagnostics.empty()) for (const auto& Root : Roots) Result.Roots.push_back(ResolveIndex(Root));
		if (!Result.Diagnostics.empty())
		{
			Result.IR = {};
			Result.Roots.clear();
			Result.Parameters.clear();
			Result.Collections.clear();
			Result.Sources.clear();
			Result.Dependencies.clear();
		}
		else
		{
			std::ranges::sort(Result.Parameters, {}, &FMaterialCompilerParameterDeclaration::Id);
			std::ranges::sort(Result.Collections, {}, &FMaterialParameterCollectionLayout::CollectionId);
			std::ranges::sort(Result.Dependencies, {}, &FFunctionDependency::AssetPath);
			Result.bSucceeded = true;
		}
		return std::move(Result);
	}

	auto BuildGraph(std::span<DMaterialExpression* const> Expressions,
		std::span<const FMaterialExpressionInput> Roots, FBuildEnvironment Environment) -> FBuildResult
	{
		FGraphBuilderImpl Context(Expressions, std::move(Environment));
		return Context.Finish(Roots);
	}
}
