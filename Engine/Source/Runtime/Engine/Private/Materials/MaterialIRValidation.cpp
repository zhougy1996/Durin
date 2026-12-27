#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialCustomOutput.h"
#include "MaterialIRValidation.h"

namespace Durin
{
	auto MaterialBuildPrivate::DescribeParameter(const MIR::FValue& Node) -> FMaterialCompilerParameterDeclaration
	{
		const auto& Id = Node.Get<MIR::FParameter>().GetId();
		switch (Node.ResultType)
		{
		case EMaterialProgramValueType::Float: return {Id, EMaterialParameterType::Scalar};
		case EMaterialProgramValueType::Float2: return {Id, EMaterialParameterType::Vector2};
		case EMaterialProgramValueType::Float3: return {Id, EMaterialParameterType::Vector};
		case EMaterialProgramValueType::Float4: return {Id, EMaterialParameterType::Vector4};
		case EMaterialProgramValueType::TextureCube: return {Id, EMaterialParameterType::Texture, EMaterialTextureDimension::TextureCube};
		default: return {Id, EMaterialParameterType::Texture};
		}
	}

	auto MaterialBuildPrivate::ChargeInputText(const MIR::FValue& Node, size_t& RemainingText) -> std::expected<void, std::string>
	{
		size_t TextSize = 0;
		if (const auto* Parameter = Node.As<MIR::FParameter>())
		{
			if (Parameter->GetName().size() > FName::StringBufferSize)
				return std::unexpected("Material IR parameter name exceeds the supported byte bound.");
			TextSize = Parameter->GetName().size();
		}
		else if (const auto* Call = Node.As<MIR::FShaderFunctionCall>(); Call && Call->IsValid())
			TextSize = Call->GetDefinition().Body.size();
		if (TextSize > RemainingText)
			return std::unexpected("Material IR input text exceeds the supported byte bound.");
		RemainingText -= TextSize;
		return {};
	}

	static auto ValidateGraphStructure(const MIR::FModule& IR) -> std::expected<void, std::string>
	{
		if (IR.GetValues().size() > MaterialFunctionMaxExpandedNodes)
			return std::unexpected("Material IR exceeds the expanded value count bound.");

		size_t RemainingText = MaterialProgramMaxInputTextBytes;
		for (const auto& Node : IR.GetValues().View())
		{
			if (!Node.HasValidInstruction() || !IsValidMaterialValueSemantics(Node.GetSemantics()))
				return std::unexpected("Material IR contains an invalid instruction or value semantics.");
			if (auto Charge = MaterialBuildPrivate::ChargeInputText(Node, RemainingText); !Charge) return Charge;
		}

		if (IR.Domain > EMaterialDomain::PostProcess)
			return std::unexpected("Unsupported material domain.");

		if (IR.GetAttributeRoots().size() != FMaterialAttributeDefinitionMap::GetDefinitions().size())
			return std::unexpected("Material IR attribute schema is incomplete.");

		for (const auto* Group : {&IR.GetAttributeRoots(), &IR.GetCustomOutputRoots()})
		{
			const auto& Roots = *Group;
			const bool bCustom = Group == &IR.GetCustomOutputRoots();
			std::unordered_set<FGuid> Seen;

			for (const auto& Root : Roots)
			{
				const auto* Field = bCustom ? nullptr : FMaterialAttributeDefinitionMap::Find(Root.AttributeID);
				const auto* Slot = bCustom ? FindMaterialCustomOutputSlot(Root.AttributeID) : nullptr;
				const auto* Semantics = Field ? &Field->Semantics : Slot ? &Slot->Semantics : nullptr;
				if (!Semantics || !Seen.insert(Root.AttributeID).second || Root.GetSemantics() != *Semantics
					|| !std::isfinite(Root.Literal.X) || !std::isfinite(Root.Literal.Y)
					|| !std::isfinite(Root.Literal.Z) || !std::isfinite(Root.Literal.W)
					|| (Root.bExpression && (Root.ExpressionIndex >= IR.GetValues().size() || IR.GetValues()[Root.ExpressionIndex].ResultType != Root.Type)))
					return std::unexpected("Material IR attribute root is invalid.");
			}
		}

		return {};
	}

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
		if (const auto Structure = ValidateGraphStructure(IR); !Structure)
		{
			Result.Diagnostics.push_back({.Message = Structure.error()});
			return Result;
		}
		// Validate the detached IR directly before indexed source generation.
		const auto Fail = [&](std::string Message) {
			Result.Diagnostics.push_back({.Message = std::move(Message)});
		};
		std::vector<uint32> Depth(IR.GetValues().size(), 1);
		uint32 LinkCount = static_cast<uint32>(std::ranges::count(IR.GetCustomOutputRoots(), true, &MIR::FModule::FAttributeRoot::bExpression));
		LinkCount += static_cast<uint32>(
			std::ranges::count(IR.GetAttributeRoots(), true, &MIR::FModule::FAttributeRoot::bExpression));
		for (uint32 Index = 0; Index < IR.GetValues().size(); ++Index)
		{
			const auto& Node = IR.GetValues()[Index];
			const auto Signature = MaterialBuildPrivate::GetInstructionSignature(Node);
			if (!Signature)
			{
				Fail("Material IR opcode, result type, or input count is invalid.");
				return Result;
			}
			LinkCount += static_cast<uint32>(Node.GetUses().size());
			if (LinkCount > MaterialFunctionMaxExpandedLinks)
			{
				Fail("Material IR input count exceeds the expanded graph bound.");
				return Result;
			}
			const auto Path = MaterialBuildPrivate::InputDepth(Node.GetUses(), Index, [&](uint32 I) { return Depth[I]; });
			if (!Path) { Fail(Path.error()); return Result; }
			Depth[Index] = *Path;
			const auto Stages = MaterialBuildPrivate::ValidateInstruction(Node, *Signature, IR.GetValues());
			if (!Stages || *Stages != Node.LegalStages)
			{
				Fail(Stages ? "Material IR stage does not match its instruction." : Stages.error());
				return Result;
			}
			if (Node.As<MIR::FParameter>())
			{
				const auto Expected = MaterialBuildPrivate::DescribeParameter(Node);
				const auto Field = std::ranges::find(Parameters, Expected.Id, &FMaterialCompilerParameterDeclaration::Id);
				if (Field == Parameters.end() || *Field != Expected)
				{
					Fail("Material IR parameter is missing or has an incompatible binding type.");
					return Result;
				}
			}
		}
		for (const auto& Input : IR.GetRoots())
		{
			if (Input.bExpression && !MaterialStagesContain(IR.GetValues()[Input.ExpressionIndex].LegalStages, Input.LegalStages))
			{
				Fail("Material IR root requires a value of the declared type and shader stage.");
				return Result;
			}
		}
		Result.bSucceeded = true;
		return Result;
	}
}
