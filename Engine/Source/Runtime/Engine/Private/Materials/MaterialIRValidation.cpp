#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialInstructionEncoding.h"
#include "MaterialIRValidation.h"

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
		if (const auto Structure = MaterialBuildPrivate::ValidateCanonicalIR(IR); !Structure)
		{
			Result.Diagnostics.push_back({.Message = Structure.error()});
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
			const auto Signature = MaterialBuildPrivate::GetInstructionSignature(Node);
			if (!Signature || std::holds_alternative<MIR::EAuthoring>(Node.Instruction))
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
			const auto Stages = MaterialBuildPrivate::ValidateInstruction(Node, *Signature, IR.Nodes,
				std::span(Depth).first(Index), Depth[Index]);
			if (!Stages || *Stages != Node.LegalStages)
			{
				Fail(Stages ? "Material IR stage does not match its instruction." : Stages.error());
				return Result;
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
		}
		for (const auto& Input : IR.GetRoots())
		{
			const auto* Definition = FMaterialAttributeDefinitionMap::Find(Input.AttributeID);
			if (Definition && IR.bAggregateAttributes) continue;
			if (Input.bExpression && !MaterialStagesContain(IR.Nodes[Input.ExpressionIndex].LegalStages, Input.LegalStages))
			{
				Fail("Material IR root requires a value of the declared type and shader stage.");
				return Result;
			}
		}
		Result.bSucceeded = true;
		return Result;
	}
}
