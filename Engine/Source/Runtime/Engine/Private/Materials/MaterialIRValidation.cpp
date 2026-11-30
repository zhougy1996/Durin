#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialCompileTestSupport.h"

namespace Durin
{
	auto MIR::Validate(const MIR::FModule& IR, const FMaterialRenderLayout& Layout) -> FMaterialProgramValidationResult
	{
		const auto Valid = ValidateCompiledMaterialLayout(Layout);
		if (!Valid)
		{
			FMaterialProgramValidationResult Result;
			Result.Diagnostics.push_back({.Message = std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Valid.Error), Valid.ParameterId.IsValid() ? std::format(" [parameter {}]", Valid.ParameterId.ToString()) : "", Valid.FieldIndex)});
			return Result;
		}
		std::vector<FMaterialCompilerParameterDeclaration> Parameters;
		for (const auto& Field : Layout.Fields)
		{
			EMaterialParameterType Type;
			switch (Field.Type)
			{
			case EMaterialRenderValueType::Scalar: Type = EMaterialParameterType::Scalar; break;
			case EMaterialRenderValueType::Vector2: Type = EMaterialParameterType::Vector2; break;
			case EMaterialRenderValueType::Vector3: Type = EMaterialParameterType::Vector; break;
			case EMaterialRenderValueType::Vector4: Type = EMaterialParameterType::Vector4; break;
			default: Type = EMaterialParameterType::Texture; break;
			}
			Parameters.push_back({Field.ParameterId, Type, Field.Type == EMaterialRenderValueType::TextureCube
				? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D});
		}
		return MIR::Validate(IR, Parameters);
	}

	auto MIR::Validate(const MIR::FModule& IR, std::span<const FMaterialCompilerParameterDeclaration> Parameters)
		-> FMaterialProgramValidationResult
	{
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::ValidateIR);
		FMaterialProgramValidationResult Result;
		std::set<FMaterialFieldKey> ParameterIds;
		if (Parameters.size() > MaterialMaxParameterDefinitionCount)
		{
			Result.Diagnostics.push_back({.Message = "IR parameter declaration count exceeds its bound."});
			return Result;
		}
		for (const auto& Parameter : Parameters)
			if (!Parameter.Id.GetName() || !Parameter.Id.IsValid() || !ParameterIds.insert(Parameter.Id).second
				|| Parameter.TextureDimension > EMaterialTextureDimension::TextureCube
				|| (Parameter.Type != EMaterialParameterType::Texture && Parameter.TextureDimension != EMaterialTextureDimension::Texture2D)
				|| (Parameter.Type != EMaterialParameterType::Scalar && Parameter.Type != EMaterialParameterType::Vector2
					&& Parameter.Type != EMaterialParameterType::Vector && Parameter.Type != EMaterialParameterType::Vector4
					&& Parameter.Type != EMaterialParameterType::Texture))
			{
				Result.Diagnostics.push_back({.Message = "IR parameter declaration is invalid or duplicated."});
				return Result;
			}
		FByteBuffer Canonical;
		const auto Error = MIR::EncodeCanonical(IR, Canonical);
		if (!Error)
		{
			Result.Diagnostics.push_back({.Message = Error.error()});
			return Result;
		}
		// Validate the detached IR directly before indexed source generation.
		const auto Fail = [&](std::string Message) {
			Result.Diagnostics.push_back({.Message = std::move(Message)});
		};
		std::vector<uint32> Depth(IR.Nodes.size(), 1);
		uint32 LinkCount = static_cast<uint32>(std::ranges::count(IR.CustomOutputRoots, true, &MIR::FModule::FAttributeRoot::bExpression));
		LinkCount += IR.bAggregateAttributes ? 1u : static_cast<uint32>(
			std::ranges::count(IR.AttributeRoots, true, &MIR::FModule::FAttributeRoot::bExpression));
		for (uint32 Index = 0; Index < IR.Nodes.size(); ++Index)
		{
			const auto& Node = IR.Nodes[Index];
			const auto Signature = GetMaterialProgramNodeSignature(Node.GetInstruction(), Node.ResultType);
			if (MIR::Matches(Node.GetInstruction(), MIR::EAuthoring::TextureSampleParameterCube) || (MIR::InRange(Node.GetInstruction(), MIR::EAuthoring::FunctionInput, MIR::EAuthoring::AppendVector)) || !Signature || Node.Inputs.size() != Signature->InputCount)
			{
				Fail("Material IR opcode, result type, or input count is invalid.");
				return Result;
			}
			LinkCount += static_cast<uint32>(Node.Inputs.size());
			if (LinkCount > MaterialFunctionMaxExpandedLinks)
			{
				Fail("Material IR input count exceeds the expanded graph bound.");
				return Result;
			}
			for (size_t Slot = 0; Slot < Node.Inputs.size(); ++Slot)
			{
				const auto Input = Node.Inputs[Slot];
				if (Input >= Index)
				{
					Fail("Material IR inputs must refer to an earlier expression.");
					return Result;
				}
				const auto Accepted = Signature->Inputs[Slot];
				if (!std::ranges::contains(Accepted, IR.Nodes[Input].ResultType))
				{
					Fail("Material IR input type does not match its opcode signature.");
					return Result;
				}
				Depth[Index] = std::max(Depth[Index], Depth[Input] + 1);
			}
			std::vector<FMaterialValueSemantics> InputSemantics;
			InputSemantics.reserve(Node.Inputs.size());
			for (const auto Input : Node.Inputs)
				InputSemantics.push_back(IR.Nodes[Input].GetSemantics());
			if (Node.ScalarBroadcastMask >> Node.Inputs.size())
			{
				Fail("Material IR input stage, spatial kind, or coordinate space is incompatible with its opcode.");
				return Result;
			}
			for (size_t Slot = 0; Slot < InputSemantics.size(); ++Slot)
				if (Node.ScalarBroadcastMask & (1u << Slot))
				{
					const auto& Broadcast = IR.Nodes[Node.Inputs[Slot]];
					if (!MIR::InRange(Broadcast.GetInstruction(), MIR::EComposite::Splat2, MIR::EComposite::Splat4)
						|| Broadcast.Inputs.size() != 1
						|| IR.Nodes[Broadcast.Inputs[0]].ResultType != EMaterialProgramValueType::Float)
					{
						Fail("Material IR input stage, spatial kind, or coordinate space is incompatible with its opcode.");
						return Result;
					}
					InputSemantics[Slot].Type = EMaterialProgramValueType::Float;
				}
			auto ExpectedSemantics = ResolveMaterialProgramNodeSemantics(
				Node.GetInstruction(), Node.ResultType, InputSemantics);
			if (MIR::Matches(Node.GetInstruction(), MIR::FConstant{})
				&& Node.SpatialKind != EMaterialSpatialKind::None)
				ExpectedSemantics = Node.GetSemantics();
			if (ExpectedSemantics && MIR::Matches(Node.GetInstruction(), MIR::FSwizzle{}))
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
					ExpectedSemantics = FMaterialValueSemantics{Node.ResultType,
						Input.Stages, Input.Kind, Input.Space};
				if (Node.SpatialKind != EMaterialSpatialKind::None
					|| Node.CoordinateSpace != EMaterialCoordinateSpace::None)
				{
					const bool bIdentityWidth = (bSelectXYZ
						&& Node.SpatialKind != EMaterialSpatialKind::ScreenCoordinate)
						|| (bSelectXY
							&& Node.SpatialKind == EMaterialSpatialKind::ScreenCoordinate);
					if (Input.Kind == EMaterialSpatialKind::None && bIdentityWidth)
						ExpectedSemantics = FMaterialValueSemantics{Node.ResultType,
							Input.Stages, Node.SpatialKind, Node.CoordinateSpace};
				}
			}
			if (!ExpectedSemantics || *ExpectedSemantics != Node.GetSemantics())
			{
				Fail("Material IR input stage, spatial kind, or coordinate space is incompatible with its opcode.");
				return Result;
			}
			if (Depth[Index] > MaterialProgramMaxDepth)
			{
				Fail("Material IR expression depth exceeds the supported bound.");
				return Result;
			}
			if (MIR::Matches(Node.GetInstruction(), MIR::FConstant{}))
			{
				const std::array Values{Node.GetLiteral().X, Node.GetLiteral().Y, Node.GetLiteral().Z, Node.GetLiteral().W};
				for (uint32 Component = 0; Component <= static_cast<uint32>(Node.ResultType); ++Component)
					if (!std::isfinite(Values[Component]))
					{
						Fail("Material IR constant components must be finite.");
						return Result;
					}
			}
			if (MIR::Matches(Node.GetInstruction(), MIR::EParameter::Parameter) || MIR::Matches(Node.GetInstruction(), MIR::EParameter::TextureParameter))
			{
				const auto Field = std::ranges::find(Parameters, Node.GetParameterId(), &FMaterialCompilerParameterDeclaration::Id);
				const auto Expected = [&] {
					switch (Node.ResultType)
					{
					case EMaterialProgramValueType::Float: return EMaterialParameterType::Scalar;
					case EMaterialProgramValueType::Float2: return EMaterialParameterType::Vector2;
					case EMaterialProgramValueType::Float3: return EMaterialParameterType::Vector;
					case EMaterialProgramValueType::Float4: return EMaterialParameterType::Vector4;
					default: return EMaterialParameterType::Texture;
					}
				}();
				if (!Node.GetParameterId().IsValid() || Field == Parameters.end()
					|| Field->Type != Expected || (Expected == EMaterialParameterType::Texture
						&& Field->TextureDimension != (Node.ResultType == EMaterialProgramValueType::TextureCube
							? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D)))
				{
					Fail("Material IR parameter is missing or has an incompatible binding type.");
					return Result;
				}
			}
			if (MIR::Matches(Node.GetInstruction(), MIR::ETexture::TextureSampleCube))
			{
				const auto& Direction = IR.Nodes[Node.Inputs[1]];
				const auto V = Direction.GetLiteral();
				if (MIR::Matches(Direction.GetInstruction(), MIR::FConstant{}) && V.X == 0 && V.Y == 0 && V.Z == 0)
				{
					Fail("TextureCube direction must be nonzero.");
					return Result;
				}
			}
			if (MIR::Matches(Node.GetInstruction(), MIR::FSwizzle{}))
			{
				const std::array Mask{Node.GetSwizzle().Components[0], Node.GetSwizzle().Components[1], Node.GetSwizzle().Components[2], Node.GetSwizzle().Components[3]};
				if (Node.GetSwizzle().Length == 0 || Node.GetSwizzle().Length > 4
					|| Node.GetSwizzle().Length != static_cast<uint32>(Node.ResultType) + 1)
				{
					Fail("Material IR swizzle length does not match its result width.");
					return Result;
				}
				for (uint8 Component = 0; Component < Node.GetSwizzle().Length; ++Component)
					if (Mask[Component] > static_cast<uint32>(IR.Nodes[Node.Inputs[0]].ResultType))
					{
						Fail("Material IR swizzle component exceeds its input width.");
						return Result;
					}
			}
		}
		for (const auto& Input : IR.GetRoots())
		{
			const auto* Definition = FMaterialAttributeDefinitionMap::Find(Input.AttributeID);
			if (Definition && IR.bAggregateAttributes) continue;
			if (Input.bExpression)
			{
				const auto Actual = IR.Nodes[Input.ExpressionIndex].GetSemantics();
				if (Definition && Definition->Property == EMaterialProperty::MP_WorldPositionOffset
					? !IsMaterialWorldPositionOffsetSemantics(Actual)
					: (Actual.Type != Input.Type || Actual.Kind != Input.SpatialKind
					|| Actual.Space != Input.CoordinateSpace
					|| !MaterialStagesContain(Actual.Stages, Input.LegalStages)))
				{
					Fail("Material IR surface root requires a Pixel value with the exact attribute semantics.");
					return Result;
				}
			}
			if (!Input.bExpression)
			{
				const std::array Values{Input.Literal.X, Input.Literal.Y, Input.Literal.Z, Input.Literal.W};
				if (!std::ranges::all_of(Values | std::views::take(static_cast<uint32>(Input.Type) + 1),
					[](float Value) { return std::isfinite(Value); }))
				{
					Fail("Material IR surface defaults must be finite.");
					return Result;
				}
			}
		}
		Result.bSucceeded = true;
		return Result;
	}
}
